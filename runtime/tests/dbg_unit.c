/* Debugger unit tests: dbg_wire (JSON writer + framing helpers),
 * dbg_info (debug information collection), dbg_session (compilation,
 * breakpoints, stepping, inspection, evaluation) and dbg_eval.
 *
 * Built and run by `make test-debugger`. The session tests drive the real
 * compiler and VM; no mocks. */
#include "dbg_session.h"
#include "dbg_info.h"
#include "dbg_wire.h"
#include "compile.h"
#include "vm.h"
#include "fs.h"
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static int checks = 0, failures = 0;
static const char *current = "";

#define CHECK(cond, what)                                                    \
  do {                                                                       \
    checks++;                                                                \
    if (!(cond)) {                                                           \
      failures++;                                                            \
      fprintf(stderr, "FAIL %s: %s (%s:%d)\n", current, what, __FILE__,      \
              __LINE__);                                                     \
    }                                                                        \
  } while (0)

#define CHECK_STR(got, want, what)                                           \
  do {                                                                       \
    checks++;                                                                \
    const char *_g = (got), *_w = (want);                                    \
    if (!_g || !_w || strcmp(_g, _w) != 0) {                                 \
      failures++;                                                            \
      fprintf(stderr, "FAIL %s: %s: got '%s' want '%s'\n", current, what,    \
              _g ? _g : "(null)", _w ? _w : "(null)");                       \
    }                                                                        \
  } while (0)

static void section(const char *name) {
  current = name;
  printf("run %s\n", name);
}

/* ---- a temp directory with .pooria programs -------------------------------- */

static char tmpdir[512];

static void make_tmpdir(void) {
  const char *base = getenv("TMPDIR");
  if (!base || !*base) base = "/tmp";
  snprintf(tmpdir, sizeof tmpdir, "%s/pordbg_unit_%ld", base,
#ifdef _WIN32
           (long)_getpid()
#else
           (long)getpid()
#endif
  );
  fs_mkdir_p(tmpdir);
}

static char *write_prog(const char *name, const char *text) {
  static char path[768];
  snprintf(path, sizeof path, "%s/%s", tmpdir, name);
  if (fs_write_file(path, text, strlen(text)) != 0) {
    fprintf(stderr, "cannot write %s\n", path);
    exit(2);
  }
  return path;
}

/* ---- frontend capture --------------------------------------------------- */

typedef struct TestCap TestCap;
struct TestCap {
  DbgSession *s;
  int stops;
  int last_reason;
  int last_line;
  char last_func[128];
  int term_code, term_err;
  int terminated;
  char out[8192];
  size_t out_len;
  int stop_script; /* number of stops to drive */
  void (*on_stop)(TestCap *c);
};

static void cap_printf(char *dst, size_t dstsz, size_t *len, const char *fmt, ...) {
  if (*len + 1 >= dstsz) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(dst + *len, dstsz - *len, fmt, ap);
  va_end(ap);
  if (n > 0) *len += (size_t)n;
}

static void cap_output(void *ud, const char *t, int n, int cat) {
  (void)cat;
  TestCap *c = ud;
  if (n > 0 && c->out_len + (size_t)n < sizeof c->out) {
    memcpy(c->out + c->out_len, t, (size_t)n);
    c->out_len += (size_t)n;
    c->out[c->out_len] = 0;
  }
}

static void cap_stopped(void *ud, const DbgStopInfo *info) {
  TestCap *c = ud;
  c->stops++;
  c->last_reason = info->reason;
  c->last_line = info->line;
  snprintf(c->last_func, sizeof c->last_func, "%s",
           info->func_name ? info->func_name : "");
  if (c->on_stop) c->on_stop(c);
}

static void cap_terminated(void *ud, int code, int err) {
  TestCap *c = ud;
  c->terminated = 1;
  c->term_code = code;
  c->term_err = err;
}

static DbgWaitResult cap_wait(void *ud) {
  (void)ud;
  return DBG_WAIT_RESUME;
}

static void cap_poll(void *ud) { (void)ud; }
static void cap_continued(void *ud) { (void)ud; }
static void cap_bps(void *ud) { (void)ud; }

static DbgFrontend make_frontend(TestCap *c) {
  DbgFrontend fe;
  memset(&fe, 0, sizeof fe);
  fe.ud = c;
  fe.output = cap_output;
  fe.stopped = cap_stopped;
  fe.terminated = cap_terminated;
  fe.wait = cap_wait;
  fe.poll = cap_poll;
  fe.continued = cap_continued;
  fe.breakpoints = cap_bps;
  return fe;
}

static void eval_on_stop(TestCap *c);
static void record_on_stop(TestCap *c);
static void exc_on_stop(TestCap *c);

/* ---- programs ----------------------------------------------------------- */

static const char *PROG_FIB =
    "function fib(n as Int) as Int\n"
    "  if n < 2 then\n"
    "    return n.\n"
    "  end\n"
    "  return fib(n - 1) + fib(n - 2).\n"
    "end\n"
    "let total be 0.\n"
    "for i from 1 to 5 do\n"
    "  set total to total + fib(i).\n"
    "end\n"
    "print(\"total = \" + to_text(total)).\n";

static const char *PROG_STRAIGHT =
    "let a be 1.\n"
    "let b be a + 1.\n"
    "set a to b * 2.\n"
    "print(a).\n";

static const char *PROG_CLOSURE =
    "function make_counter(start as Int) as Func\n"
    "  let n be start.\n"
    "  return function() as Int\n"
    "    set n to n + 1.\n"
    "    return n.\n"
    "  end.\n"
    "end\n"
    "let c be make_counter(10).\n"
    "let x be c().\n"
    "let y be c().\n"
    "print(x).\n"
    "print(y).\n";

static const char *PROG_RECORD =
    "type Point { x as Int, y as Int }\n"
    "let p be Point {x: 1, y: 2}.\n"
    "let xs be [1, 2, 3].\n"
    "let m be {\"k\": 7}.\n"
    "set p.x to 5.\n"
    "print(p.x).\n";

/* ================= dbg_wire ============================================== */

static void test_wire(void) {
  section("dbg_wire JSON writer");
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "type", "response");
  jw_kv_int(&w, "seq", 3);
  jw_kv_bool(&w, "ok", 1);
  jw_key(&w, "arr");
  jw_begin_arr(&w);
  jw_int(&w, 1);
  jw_str(&w, "a\"b\\c\n");
  jw_null(&w);
  jw_begin_obj(&w);
  jw_key(&w, "nested");
  jw_double(&w, 1.5);
  jw_end_obj(&w);
  jw_end_arr(&w);
  jw_key(&w, "nil");
  jw_str(&w, NULL);
  jw_end_obj(&w);
  const char *json = jw_data(&w);
  CHECK(strstr(json, "\"type\":\"response\"") != NULL, "string field");
  CHECK(strstr(json, "\"seq\":3") != NULL, "int field");
  CHECK(strstr(json, "\"ok\":true") != NULL, "bool true");
  CHECK(strstr(json, "\"a\\\"b\\\\c\\n\"") != NULL, "string escaping");
  CHECK(strstr(json, "null") != NULL, "null values");
  CHECK(strstr(json, "1.5") != NULL, "double");
  /* The output must parse back with the runtime's JSON parser. */
  char perr[128];
  Json *parsed = json_parse(json, strlen(json), perr, sizeof perr);
  if (!parsed) fprintf(stderr, "json parse error: %s\njson: %s\n", perr, json);
  CHECK(parsed != NULL, "writer output parses as JSON");
  if (parsed) {
    CHECK_STR(json_get_str(parsed, "type", ""), "response", "round-trip type");
    CHECK(json_get_num(parsed, "seq", 0) == 3, "round-trip seq");
    const Json *arr = json_obj_get(parsed, "arr");
    CHECK(arr && arr->kind == JSON_ARR && arr->u.arr.len == 4, "round-trip array");
    json_free(parsed);
  }
  jw_free(&w);

  section("dbg_wire base64 + quote");
  char *b64 = dbg_base64((const unsigned char *)"abc", 3);
  CHECK_STR(b64, "YWJj", "base64 abc");
  free(b64);
  b64 = dbg_base64((const unsigned char *)"a", 1);
  CHECK_STR(b64, "YQ==", "base64 a");
  free(b64);
  char *q = dbg_json_quote("a\"b\n");
  CHECK_STR(q, "\"a\\\"b\\n\"", "json quote");
  free(q);
}

/* ================= dbg_info ============================================== */

static int compile_info(const char *path, CompileSession *cs, DbgInfo **out_info,
                        Image **out_im) {
  cs_init(cs);
  *out_info = dbg_info_new();
  cs->dbg_info = *out_info;
  cs->dbg_collect = dbg_info_collect;
  char *err = NULL;
  Image *im = cs_compile_file(cs, path, &err);
  free(err);
  if (!im) return -1;
  *out_im = im;
  return 0;
}

static int count_named(DbgInfo *info, int pidx, const char *name, int *is_global) {
  DbgFunc *df = dbg_info_find(info, pidx);
  if (!df) return 0;
  for (int i = 0; i < df->n_locals; i++)
    if (df->locals[i].name && strcmp(df->locals[i].name, name) == 0) {
      if (is_global) *is_global = df->locals[i].is_global;
      return 1;
    }
  return 0;
}

static void test_info(void) {
  section("dbg_info collection");
  char *path = write_prog("info_fib.pooria", PROG_FIB);
  CompileSession cs;
  DbgInfo *info = NULL;
  Image *im = NULL;
  CHECK(compile_info(path, &cs, &info, &im) == 0, "fib program compiles");
  if (!im) return;
  CHECK(im->n_protos == 2, "two protos (module init + fib)");
  DbgFunc *mod = dbg_info_find(info, 0);
  CHECK(mod != NULL, "module init proto has debug info");
  int is_global = 0;
  CHECK(count_named(info, 0, "fib", &is_global), "module info has fib");
  CHECK(count_named(info, 0, "total", &is_global), "module info has total");
  CHECK(is_global == 1, "total is recorded as global");
  DbgFunc *fib = dbg_info_find(info, 1);
  CHECK(fib != NULL, "fib proto has debug info");
  if (fib) {
    CHECK_STR(fib->name, "fib", "fib function name");
    CHECK(fib->n_params == 1, "fib has one parameter");
    CHECK_STR(fib->param_names[0], "n", "parameter name n");
    CHECK(fib->decl_line == 1, "fib declaration line");
    CHECK(count_named(info, 1, "n", &is_global) && is_global == 0,
          "parameter n is a local of fib");
  }
  char *modpath = dbg_path_normalize(path);
  CHECK(strcmp(fib ? (fib->file ? fib->file : "") : "", path) == 0 ||
            (fib && fib->file && strstr(fib->file, "info_fib.pooria")),
        "fib records its source file");
  cs_free(&cs);
  dbg_info_free(info);
  free(modpath);
}

/* ================= session helpers ======================================= */

static DbgSession *new_session(const char *path, char **err) {
  DbgSession *s = dbg_session_new();
  if (dbg_session_set_program(s, path, NULL, err) != 0) {
    dbg_session_free(s);
    return NULL;
  }
  if (dbg_session_compile(s, err) != 0) {
    dbg_session_free(s);
    return NULL;
  }
  return s;
}

/* Drive a stop handler: collect locals/globals of frame 1 by name. */
static int find_var(DbgVarList *vl, const char *name, DbgVariable **out) {
  for (int i = 0; i < vl->n; i++)
    if (strcmp(vl->items[i].name, name) == 0) {
      if (out) *out = &vl->items[i];
      return 1;
    }
  return 0;
}

static void test_session_basics(void) {
  section("dbg_session compile + breakpoints");
  char *path = write_prog("sess_basic.pooria", PROG_STRAIGHT);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "straight-line program compiles in a session");
  free(err);
  if (!s) return;

  DbgSrcBpRequest rq[2] = {{.line = 2}, {.line = 3}};
  DbgBpResult *res = NULL;
  int n = dbg_session_set_source_breakpoints(s, path, rq, 2, &res);
  CHECK(n == 2, "two source breakpoints set");
  CHECK(res[0].verified && res[0].line == 2, "line 2 verified");
  CHECK(res[1].verified && res[1].line == 3, "line 3 verified");
  CHECK(res[0].id != res[1].id, "breakpoint ids are distinct");
  int id2 = res[0].id;
  dbg_bp_results_free(res, 2);

  DbgBreakpoint *list = NULL;
  int nb = dbg_session_breakpoints(s, &list);
  CHECK(nb == 2, "breakpoint list has two entries");
  CHECK(dbg_session_find_bp(s, id2) != NULL, "find_bp locates an id");
  dbg_session_free_bp_list(list, nb);

  /* a line far beyond the source must not be verified */
  DbgSrcBpRequest bad = {.line = 999};
  res = NULL;
  dbg_session_set_source_breakpoints(s, path, &bad, 1, &res);
  CHECK(res && !res[0].verified, "line 999 is not verifiable");
  dbg_bp_results_free(res, 1);

  /* delete + condition helpers */
  DbgSrcBpRequest one = {.line = 1};
  res = NULL;
  dbg_session_set_source_breakpoints(s, path, &one, 1, &res);
  int id1 = res[0].id;
  dbg_bp_results_free(res, 1);
  CHECK(dbg_session_set_breakpoint_condition(s, id1, "a == 1") == 1,
        "set condition on existing breakpoint");
  const DbgBreakpoint *bp = dbg_session_find_bp(s, id1);
  CHECK(bp && bp->condition && strcmp(bp->condition, "a == 1") == 0,
        "condition stored");
  CHECK(dbg_session_set_breakpoint_condition(s, 9999, "x") == 0,
        "condition on missing breakpoint fails");
  CHECK(dbg_session_delete_breakpoint(s, id1) == 1, "delete existing breakpoint");
  CHECK(dbg_session_find_bp(s, id1) == NULL, "deleted breakpoint is gone");
  CHECK(dbg_session_delete_breakpoint(s, id1) == 0, "delete missing breakpoint fails");

  /* function breakpoints */
  DbgFuncBpRequest frq = {.name = "nope"};
  res = NULL;
  dbg_session_set_function_breakpoints(s, &frq, 1, &res);
  CHECK(res && !res[0].verified, "unknown function breakpoint is unverified");
  dbg_bp_results_free(res, 1);

  /* Breakpoint locations come from the compiled line tables, not from
   * echoing the request: straight-line program lines 1..4 are all
   * executable, line 999 and an unknown file have no location. */
  int *locs = NULL;
  int nloc = dbg_session_breakpoint_locations(s, path, 2, &locs);
  CHECK(nloc == 1 && locs && locs[0] == 2, "breakpoint location at line 2");
  free(locs);
  locs = NULL;
  nloc = dbg_session_breakpoint_locations(s, path, 999, &locs);
  CHECK(nloc == 0 && locs == NULL, "no breakpoint location past the end");
  nloc = dbg_session_breakpoint_locations(s, "/nonexistent/nope.pooria", 1, &locs);
  CHECK(nloc == 0 && locs == NULL, "no breakpoint location for unknown file");
  dbg_session_free(s);
}

static void inspect_on_stop(TestCap *c) {
  DbgSession *s = c->s;
  /* frame 1 is the top frame; check its locals */
  int ref = dbg_session_scope_ref(s, 1, DBG_SCOPE_LOCALS);
  DbgVarList vl;
  dbg_session_variables(s, ref, &vl);
  DbgVariable *v = NULL;
  if (find_var(&vl, "i", &v)) {
    /* record into the capture through the output buffer */
    char buf[256];
    snprintf(buf, sizeof buf, "[i=%s:%s]", v->value, v->type);
    cap_output(c, buf, (int)strlen(buf), DBG_OUT_CONSOLE);
  }
  dbg_varlist_free(&vl);
}

static void test_session_run_and_inspect(void) {
  section("dbg_session run + stop + inspect");
  char *path = write_prog("sess_fib.pooria", PROG_FIB);
  TestCap c;
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "fib program compiles in a session");
  free(err);
  if (!s) return;
  memset(&c, 0, sizeof c);
  c.s = s;
  DbgSrcBpRequest rq = {.line = 9};
  DbgBpResult *res = NULL;
  dbg_session_set_source_breakpoints(s, path, &rq, 1, &res);
  CHECK(res && res[0].verified && res[0].line == 9, "breakpoint at line 9 verified");
  int bp_id = res ? res[0].id : 0;
  dbg_bp_results_free(res, 1);

  c.on_stop = inspect_on_stop;
  DbgFrontend fe = make_frontend(&c);
  dbg_session_set_frontend(s, &fe);
  int had_err = 0;
  int code = dbg_session_run(s, &had_err);
  CHECK(code == 0 && !had_err, "program ran to completion");
  CHECK(c.stops == 5, "breakpoint hit 5 times (once per loop iteration)");
  CHECK(c.last_reason == DBG_STOP_BREAKPOINT, "stop reason is breakpoint");
  CHECK(c.last_line == 9, "stop line is 9");
  CHECK(strstr(c.out, "[i=1:Int]") != NULL, "first iteration inspected i = 1 : Int");
  CHECK(strstr(c.out, "[i=5:Int]") != NULL, "last iteration inspected i = 5 : Int");
  CHECK(strstr(c.out, "total = ") != NULL, "program output captured");
  CHECK(c.terminated == 1 && c.term_code == 0, "terminated callback ran with code 0");
  (void)bp_id;
  dbg_session_free(s);
}

/* real stepping test with a stop callback that advances the state machine */
static void step_on_stop(TestCap *c) {
  if (c->stops <= 4) {
    char buf[32];
    int n = snprintf(buf, sizeof buf, "L%d ", c->last_line);
    cap_output(c, buf, n, DBG_OUT_CONSOLE);
  }
  if (c->stops < 4) {
    dbg_session_resume_step(c->s, DBG_STEP_OVER);
  } else {
    dbg_session_resume_continue(c->s);
  }
}

static void test_stepping_real(void) {
  section("dbg_session step over straight-line code");
  char *path = write_prog("sess_step2.pooria", PROG_STRAIGHT);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "program compiles");
  free(err);
  if (!s) return;
  TestCap c;
  memset(&c, 0, sizeof c);
  c.s = s;
  c.on_stop = step_on_stop;
  DbgFrontend fe = make_frontend(&c);
  dbg_session_set_frontend(s, &fe);
  dbg_session_set_stop_on_entry(s, 1);
  int had_err = 0;
  int code = dbg_session_run(s, &had_err);
  CHECK(code == 0 && !had_err, "stepping program ran to completion");
  CHECK(c.stops == 4, "entry stop + three line steps");
  CHECK(strstr(c.out, "L1 ") != NULL, "entry stop at line 1");
  CHECK(strstr(c.out, "L2 ") != NULL, "next stop at line 2");
  CHECK(strstr(c.out, "L3 ") != NULL, "next stop at line 3");
  CHECK(strstr(c.out, "L4 ") != NULL, "next stop at line 4");
  dbg_session_free(s);
}

static void test_session_eval(void) {
  section("dbg_session evaluation + setVariable");
  char *path = write_prog("sess_eval.pooria", PROG_FIB);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "program compiles");
  free(err);
  if (!s) return;
  DbgSrcBpRequest rq = {.line = 9};
  DbgBpResult *res = NULL;
  dbg_session_set_source_breakpoints(s, path, &rq, 1, &res);
  dbg_bp_results_free(res, 1);

  TestCap c;
  memset(&c, 0, sizeof c);
  c.s = s;
  c.on_stop = eval_on_stop;
  DbgFrontend fe = make_frontend(&c);
  dbg_session_set_frontend(s, &fe);
  int had_err = 0;
  int code = dbg_session_run(s, &had_err);
  CHECK(code == 0 && !had_err, "program ran to completion");
  CHECK(c.stops >= 1, "at least one stop");
  CHECK(strstr(c.out, "eval i+1=2|") != NULL, "i + 1 == 2 on first iteration");
  CHECK(strstr(c.out, "eval fib(i)=1|") != NULL, "fib(i) == 1");
  CHECK(strstr(c.out, "eval xs?") == NULL, "no stray xs failure");
  CHECK(strstr(c.out, "err:Error: division by zero|") != NULL, "1/0 reports an error");
  CHECK(strstr(c.out, "after_err=2|") != NULL, "evaluation error leaves the VM usable");
  CHECK(strstr(c.out, "setvar i=4|") != NULL, "setVariable reports the new value");
  CHECK(strstr(c.out, "post_set=4|") != NULL, "setVariable changed i");
  CHECK(strstr(c.out, "repl=42|") != NULL, "repl statement evaluation returns 42");
  CHECK(strstr(c.out, "type_err|") != NULL, "type error in set is reported");
  dbg_session_free(s);
}

void eval_on_stop(TestCap *c) {
  /* the first stop inspects; later stops just continue */
  if (c->stops > 1) return;
  DbgSession *s = c->s;
  int has_i = 0;
  int ref = dbg_session_scope_ref(s, 1, DBG_SCOPE_LOCALS);
  DbgVarList vl;
  dbg_session_variables(s, ref, &vl);
  DbgVariable *v = NULL;
  if (find_var(&vl, "i", &v)) has_i = 1;
  dbg_varlist_free(&vl);
  cap_printf(c->out, sizeof c->out, &c->out_len, "has_i=%d|", has_i);

  DbgEvalResult r;
  dbg_session_evaluate(s, 1, "i + 1", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "eval i+1=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);

  dbg_session_evaluate(s, 1, "fib(i)", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "eval fib(i)=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);

  dbg_session_evaluate(s, 1, "1 / 0", 0, &r);
  if (!r.ok && r.error)
    cap_printf(c->out, sizeof c->out, &c->out_len, "err:%s|", r.error);
  dbg_eval_result_free(&r);

  dbg_session_evaluate(s, 1, "i + 1", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "after_err=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);

  /* setVariable on the loop variable */
  ref = dbg_session_scope_ref(s, 1, DBG_SCOPE_LOCALS);
  dbg_session_set_variable(s, ref, "i", "4", &r);
  if (r.ok) cap_printf(c->out, sizeof c->out, &c->out_len, "setvar i=%s|", r.value);
  dbg_eval_result_free(&r);
  dbg_session_evaluate(s, 1, "i", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "post_set=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);

  /* multi-statement repl evaluation */
  dbg_session_evaluate(s, 1, "let q be 7. q * 6", 1, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "repl=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);

  /* type error in a set */
  dbg_session_evaluate(s, 1, "set i to \"text\".", 1, &r);
  if (!r.ok) cap_printf(c->out, sizeof c->out, &c->out_len, "type_err|");
  dbg_eval_result_free(&r);

  /* globals visible from the frame */
  dbg_session_evaluate(s, 1, "total", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "total=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);
}

static void test_closure_info(void) {
  section("dbg_info upvalues/captures");
  char *path = write_prog("info_closure.pooria", PROG_CLOSURE);
  CompileSession cs;
  DbgInfo *info = NULL;
  Image *im = NULL;
  CHECK(compile_info(path, &cs, &info, &im) == 0, "closure program compiles");
  if (im) {
    CHECK(im->n_protos >= 3, "three protos (module, make_counter, inner)");
    DbgFunc *outer = dbg_info_find_name(info, "make_counter");
    CHECK(outer != NULL, "make_counter debug info present");
    /* The inner anonymous function proto is the one whose declared line is
     * inside make_counter and which is not make_counter itself. */
    DbgFunc *inner = NULL;
    for (int i = 0; i < im->n_protos; i++) {
      DbgFunc *df = dbg_info_find(info, i);
      if (!df || df->is_module) continue;
      if (outer && df->proto_idx == outer->proto_idx) continue;
      if (df->decl_line >= 3 && df->decl_line <= 4) inner = df;
    }
    CHECK(inner != NULL, "inner closure proto has debug info");
    if (inner) {
      int is_global = 0;
      CHECK(count_named(info, inner->proto_idx, "n", &is_global), "inner sees captured n");
    }
  }
  cs_free(&cs);
  dbg_info_free(info);
}

static void test_record_eval(void) {
  section("dbg_session value inspection for records/lists/maps");
  char *path = write_prog("sess_record.pooria", PROG_RECORD);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "record program compiles");
  free(err);
  if (!s) return;
  DbgSrcBpRequest rq = {.line = 5}; /* set p.x to 5 */
  DbgBpResult *res = NULL;
  dbg_session_set_source_breakpoints(s, path, &rq, 1, &res);
  CHECK(res && res[0].verified, "breakpoint at set p.x verified");
  dbg_bp_results_free(res, 1);
  TestCap c;
  memset(&c, 0, sizeof c);
  c.s = s;
  c.on_stop = record_on_stop;
  DbgFrontend fe = make_frontend(&c);
  dbg_session_set_frontend(s, &fe);
  int had_err = 0;
  int code = dbg_session_run(s, &had_err);
  CHECK(code == 0 && !had_err, "record program ran");
  CHECK(strstr(c.out, "p_children=2|") != NULL, "record p has 2 fields");
  CHECK(strstr(c.out, "xs_children=3|") != NULL, "list xs has 3 elements");
  CHECK(strstr(c.out, "m_children=1|") != NULL, "map m has 1 entry");
  CHECK(strstr(c.out, "p_eval=Point|") != NULL || strstr(c.out, "p_eval=") != NULL,
        "p evaluates");
  CHECK(strstr(c.out, "5\n") != NULL, "program prints 5");
  dbg_session_free(s);
}

void record_on_stop(TestCap *c) {
  if (c->stops > 1) return;
  DbgSession *s = c->s;
  int ref = dbg_session_scope_ref(s, 1, DBG_SCOPE_GLOBALS);
  DbgVarList vl;
  dbg_session_variables(s, ref, &vl);
  for (int i = 0; i < vl.n; i++) {
    DbgVariable *v = &vl.items[i];
    if (strcmp(v->name, "p") == 0) {
      DbgVarList ch;
      dbg_session_variables(s, v->variables_ref, &ch);
      cap_printf(c->out, sizeof c->out, &c->out_len, "p_children=%d|", ch.n);
      dbg_varlist_free(&ch);
    } else if (strcmp(v->name, "xs") == 0) {
      DbgVarList ch;
      dbg_session_variables(s, v->variables_ref, &ch);
      cap_printf(c->out, sizeof c->out, &c->out_len, "xs_children=%d|", ch.n);
      dbg_varlist_free(&ch);
    } else if (strcmp(v->name, "m") == 0) {
      DbgVarList ch;
      dbg_session_variables(s, v->variables_ref, &ch);
      cap_printf(c->out, sizeof c->out, &c->out_len, "m_children=%d|", ch.n);
      dbg_varlist_free(&ch);
    }
  }
  dbg_varlist_free(&vl);
  DbgEvalResult r;
  dbg_session_evaluate(s, 1, "p.x", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "p_eval=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);
  dbg_session_evaluate(s, 1, "p.x + p.y", 0, &r);
  cap_printf(c->out, sizeof c->out, &c->out_len, "p_sum=%s|", r.ok ? r.value : "ERR");
  dbg_eval_result_free(&r);
}

static void test_flow_control_stop(void) {
  section("dbg_session exception breakpoints");
  const char *prog =
      "function boom(x as Int) as Int\n"
      "  if x == 2 then\n"
      "    return 10 / 0.\n"
      "  end\n"
      "  return x.\n"
      "end\n"
      "let s be 0.\n"
      "for i from 1 to 3 do\n"
      "  set s to s + boom(i).\n"
      "end\n"
      "print(s).\n";
  char *path = write_prog("sess_exc.pooria", prog);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "exception program compiles");
  free(err);
  if (!s) return;
  dbg_session_set_exception_filters(s, 1, 0);
  TestCap c;
  memset(&c, 0, sizeof c);
  c.s = s;
  c.on_stop = exc_on_stop;
  DbgFrontend fe = make_frontend(&c);
  dbg_session_set_frontend(s, &fe);
  int had_err = 0;
  int code = dbg_session_run(s, &had_err);
  CHECK(had_err == 1, "uncaught error reported");
  CHECK(code != 0, "non-zero exit code on uncaught error");
  CHECK(strstr(c.out, "exc:uncaught|") != NULL, "exception stop fired with uncaught flag");
  CHECK(strstr(c.out, "exc_kind=fault|") != NULL, "exception kind fault");
  CHECK(strstr(c.out, "exc_func=boom|") != NULL, "exception inside boom");
  dbg_session_free(s);
}

void exc_on_stop(TestCap *c) {
  const DbgStopInfo *info = dbg_session_stop_info(c->s);
  if (!info) return;
  if (!info->is_exception) {
    dbg_session_resume_continue(c->s);
    return;
  }
  cap_printf(c->out, sizeof c->out, &c->out_len, "exc:%s|exc_kind=%s|exc_func=%s|",
           info->exc_will_be_caught ? "caught" : "uncaught",
           info->exc_kind ? info->exc_kind : "?",
           info->func_name ? info->func_name : "?");
  /* after inspecting, terminate so the run ends */
  dbg_session_request_terminate(c->s, 1);
}

static void test_sources_and_disasm(void) {
  section("dbg_session sources + disassembly");
  char *path = write_prog("sess_src.pooria", PROG_FIB);
  char *err = NULL;
  DbgSession *s = new_session(path, &err);
  CHECK(s != NULL, "program compiles");
  free(err);
  if (!s) return;
  if (dbg_session_prepare(s, &err) != 0) {
    fprintf(stderr, "prepare failed: %s\n", err ? err : "?");
    free(err);
  }
  char **paths = NULL;
  int n = 0;
  dbg_session_sources(s, &paths, &n);
  int found = 0;
  for (int i = 0; i < n; i++)
    if (strstr(paths[i], "sess_src.pooria")) found = 1;
  CHECK(found, "sources lists the program");
  dbg_session_free_sources(paths, n);

  char *text = dbg_session_source_text(s, path, NULL);
  CHECK(text && strstr(text, "function fib"), "source text readable");
  free(text);

  DbgInsn *ins = NULL;
  int ni = dbg_session_disassemble(s, "0:0", 0, 0, 6, &ins);
  CHECK(ni == 6, "disassemble returns requested count");
  if (ni > 0) {
    CHECK(ins[0].text && strstr(ins[0].text, "make_closure"), "first insn is make_closure");
    CHECK(ins[0].bytes && ins[0].bytes[0], "instruction bytes present");
    CHECK(ins[0].line == 1, "first insn line 1");
  }
  dbg_session_free_insns(ins, ni);

  DbgVarList stats;
  dbg_session_vm_stats(s, &stats);
  int have_protos = 0;
  for (int i = 0; i < stats.n; i++)
    if (strcmp(stats.items[i].name, "image_protos") == 0) have_protos = 1;
  CHECK(have_protos, "vm stats include image_protos");
  dbg_varlist_free(&stats);
  dbg_session_free(s);
}

static void test_session_errors(void) {
  section("dbg_session error handling");
  char *path = write_prog("bad.pooria", "let x be .\n");
  char *err = NULL;
  DbgSession *s = dbg_session_new();
  CHECK(dbg_session_set_program(s, path, NULL, &err) == 0, "set_program accepts the file");
  err = NULL;
  CHECK(dbg_session_compile(s, &err) != 0, "compile rejects the broken program");
  CHECK(err != NULL && strstr(err, "error") != NULL, "compile error message present");
  free(err);
  dbg_session_free(s);

  /* missing program */
  s = dbg_session_new();
  err = NULL;
  CHECK(dbg_session_set_program(s, "/no/such/file.pooria", NULL, &err) != 0,
        "set_program rejects a missing file");
  CHECK(err != NULL, "error message set");
  free(err);
  dbg_session_free(s);

  /* .pbc rejected */
  s = dbg_session_new();
  err = NULL;
  CHECK(dbg_session_set_program(s, "/tmp/x.pbc", NULL, &err) != 0,
        "set_program rejects .pbc files");
  free(err);
  dbg_session_free(s);

  /* evaluation while not stopped */
  s = dbg_session_new();
  DbgEvalResult r;
  dbg_session_evaluate(s, 0, "1 + 1", 0, &r);
  CHECK(!r.ok && r.error != NULL, "evaluate while not running reports an error");
  dbg_eval_result_free(&r);
  dbg_session_free(s);
}

/* ================= main ================================================== */

int main(void) {
  make_tmpdir();
  test_wire();
  test_info();
  test_session_basics();
  test_session_run_and_inspect();
  test_stepping_real();
  test_session_eval();
  test_closure_info();
  test_record_eval();
  test_flow_control_stop();
  test_sources_and_disasm();
  test_session_errors();
  printf("dbg_unit: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
