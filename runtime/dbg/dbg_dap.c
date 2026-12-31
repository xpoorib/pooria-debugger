/* Debug Adapter Protocol (DAP) server for POORIA.
 *
 * Transport: Content-Length framed JSON on stdin/stdout (see dbg_wire.c).
 * The adapter owns one DbgSession and translates DAP requests to session
 * calls. Program execution happens synchronously inside dbg_session_run();
 * while stopped, the session calls back into `fe.wait`, which pumps and
 * dispatches incoming DAP requests until a resume command arrives.
 *
 * Supported: launch/attach-style launch, setBreakpoints (source),
 * setFunctionBreakpoints, setInstructionBreakpoints, setExceptionBreakpoints,
 * configurationDone, threads, stackTrace, scopes, variables, setVariable,
 * evaluate (repl/watch/hover), source, loadedSources, disassemble,
 * continue/next/stepIn/stepOut/stepBack(unsupported), pause,
 * steppingGranularity=instruction via `stepIn` with granularity,
 * terminate/disconnect/restart, exceptionInfo, setBreakpoints conditions,
 * hit conditions and logpoints, stackTraceFormat etc.
 * Not supported: dataBreakpoints, goto/gotoTargets, readMemory/writeMemory,
 * stepBack/stepBackIn/stepBackOut/reverseContinue, setVariable on registers.
 */
#include "dbg_dap.h"
#include "dbg_internal.h"
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#define DAP_PROTOCOL_VERSION 1

typedef struct {
  DbgSession *session;
  DapReader reader;
  int seq;
  int configured;
  int launched;
  int terminating;
  int disconnect_terminate;
  int client_supports_eval_hover;
  int client_supports_invalidated;
  int client_supports_terminate;
  int client_supports_restart;
  int exit_after_run;
  int run_outcome_valid;
  int run_exit_code;
  int run_had_error;
  int stop_seq;
  /* capabilities requested by the client */
  int supports_step_granularity_instruction;
} Dap;

static Dap *G;

/* ================= outgoing messages =================================== */

static void dap_send_json(const char *json) {
  dap_write_frame(json);
}

static void send_response_raw(int req_seq, const char *command, int success,
                              const char *message, const char *body_json) {
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_int(&w, "seq", ++G->seq);
  jw_kv_str(&w, "type", "response");
  jw_kv_int(&w, "request_seq", req_seq);
  jw_kv_bool(&w, "success", success);
  jw_kv_str(&w, "command", command);
  if (message) jw_kv_str(&w, "message", message);
  if (body_json) {
    jw_key(&w, "body");
    jw_raw(&w, body_json);
  }
  jw_end_obj(&w);
  dap_send_json(jw_data(&w));
  jw_free(&w);
}

static void send_response(int req_seq, const char *command, const char *body_json) {
  send_response_raw(req_seq, command, 1, NULL, body_json);
}

static void send_error(int req_seq, const char *command, const char *fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  send_response_raw(req_seq, command, 0, msg, NULL);
}

static void send_event(const char *event, const char *body_json) {
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_int(&w, "seq", ++G->seq);
  jw_kv_str(&w, "type", "event");
  jw_kv_str(&w, "event", event);
  if (body_json) {
    jw_key(&w, "body");
    jw_raw(&w, body_json);
  }
  jw_end_obj(&w);
  dap_send_json(jw_data(&w));
  jw_free(&w);
}

/* ================= capabilities ======================================== */

/* ================= frontend callbacks ================================== */

static void on_output(void *ud, const char *text, int len, int category) {
  (void)ud;
  if (len <= 0) return;
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "category", category == DBG_OUT_STDERR ? "stderr" : "stdout");
  jw_key(&w, "output");
  jw_strn(&w, text, len);
  jw_end_obj(&w);
  send_event("output", jw_data(&w));
  jw_free(&w);
}

static void on_terminated(void *ud, int exit_code, int had_error) {
  (void)ud;
  G->run_outcome_valid = 1;
  G->run_exit_code = exit_code;
  G->run_had_error = had_error;
}

static void on_continued(void *ud) { (void)ud; }

static void on_bp_change(void *ud) { (void)ud; }

/* forward */
static void pump_requests(int timeout_ms);

static void on_poll(void *ud) {
  (void)ud;
  pump_requests(0);
}

static void on_stopped(void *ud, const DbgStopInfo *info) {
  (void)ud;
  const char *reason = "step";
  switch (info->reason) {
    case DBG_STOP_BREAKPOINT: reason = "breakpoint"; break;
    case DBG_STOP_STEP: reason = "step"; break;
    case DBG_STOP_EXCEPTION: reason = "exception"; break;
    case DBG_STOP_PAUSE: reason = "pause"; break;
    case DBG_STOP_ENTRY: reason = "entry"; break;
    default: reason = "step"; break;
  }
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_int(&w, "threadId", DBG_THREAD_ID);
  jw_kv_str(&w, "reason", reason);
  if (info->reason == DBG_STOP_BREAKPOINT && info->bp_id > 0) {
    jw_key(&w, "hitBreakpointIds");
    jw_begin_arr(&w);
    jw_int(&w, info->bp_id);
    jw_end_arr(&w);
  }
  if (info->is_exception) {
    jw_kv_str(&w, "text", info->exc_message ? info->exc_message : "error");
    jw_kv_str(&w, "description", info->exc_kind ? info->exc_kind : "error");
  }
  jw_end_obj(&w);
  G->stop_seq++;
  send_event("stopped", jw_data(&w));
  jw_free(&w);
}

/* wait() is called by the session while stopped: pump protocol messages
 * until the frontend asks to resume, terminate or restart. */
static void handle_message(const char *body);
static int g_resume_requested = 0;

static DbgWaitResult on_wait(void *ud) {
  Dap *d = ud;
  g_resume_requested = 0;
  for (;;) {
    if (d->terminating) return DBG_WAIT_TERMINATE;
    char *body = NULL;
    int got = dap_reader_next(&d->reader, 100, &body);
    if (got == 1) {
      handle_message(body);
      free(body);
      if (d->terminating) return DBG_WAIT_TERMINATE;
      if (g_resume_requested) {
        g_resume_requested = 0;
        return DBG_WAIT_RESUME;
      }
      continue;
    }
    if (got < 0) {
      /* client disconnected while stopped */
      d->terminating = 1;
      return DBG_WAIT_TERMINATE;
    }
    if (g_resume_requested) {
      g_resume_requested = 0;
      return DBG_WAIT_RESUME;
    }
  }
}

/* ================= JSON helpers ======================================== */

static const char *jstr(const Json *o, const char *k) {
  const Json *v = o ? json_obj_get(o, k) : NULL;
  if (!v || v->kind != JSON_STR) return NULL;
  return v->u.str;
}

static long long jint(const Json *o, const char *k, long long def) {
  const Json *v = o ? json_obj_get(o, k) : NULL;
  if (!v) return def;
  if (v->kind == JSON_NUM) return (long long)v->u.num;
  if (v->kind == JSON_BOOL) return v->u.b;
  return def;
}

static int jbool(const Json *o, const char *k, int def) {
  const Json *v = o ? json_obj_get(o, k) : NULL;
  if (!v) return def;
  if (v->kind == JSON_BOOL) return v->u.b;
  if (v->kind == JSON_NUM) return v->u.num != 0;
  return def;
}

/* ================= path mapping ======================================== */

/* Normalize a path from the client to the form used by the session. */
static char *client_path(const char *path) {
  return dbg_path_normalize(path);
}

/* ================= request bodies ====================================== */

static void build_threads(int req_seq) {
  const char *body = "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}";
  send_response(req_seq, "threads", body);
}

static void build_stack_trace(Dap *d, int req_seq, const Json *args) {
  int start = (int)jint(args, "startFrame", 0);
  int levels = (int)jint(args, "levels", 0);
  DbgFrameInfo *frames = NULL;
  int n = dbg_session_stack(d->session, &frames);
  if (start < 0) start = 0;
  if (start > n) start = n;
  int end = n;
  if (levels > 0 && start + levels < end) end = start + levels;
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "stackFrames");
  jw_begin_arr(&w);
  for (int i = start; i < end; i++) {
    DbgFrameInfo *f = &frames[i];
    jw_begin_obj(&w);
    jw_kv_int(&w, "id", f->id);
    jw_kv_str(&w, "name", f->name ? f->name : "?");
    jw_key(&w, "source");
    jw_begin_obj(&w);
    if (f->file) {
      jw_kv_str(&w, "path", f->file);
      jw_kv_str(&w, "name", f->source_name ? f->source_name : f->file);
    } else {
      jw_kv_str(&w, "name", f->source_name ? f->source_name : "<unknown>");
    }
    jw_end_obj(&w);
    jw_kv_int(&w, "line", f->line > 0 ? f->line : 0);
    jw_kv_int(&w, "column", f->column > 0 ? f->column : 1);
    if (f->instruction_ref) jw_kv_str(&w, "instructionPointerReference", f->instruction_ref);
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_kv_int(&w, "totalFrames", n);
  jw_end_obj(&w);
  send_response(req_seq, "stackTrace", jw_data(&w));
  jw_free(&w);
  dbg_session_free_frames(frames, n);
}

static void build_scopes(Dap *d, int req_seq, const Json *args) {
  int frame_id = (int)jint(args, "frameId", 0);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "scopes");
  jw_begin_arr(&w);
  struct { const char *name; int kind; const char *hint; int expensive; } sc[] = {
      {"Locals", DBG_SCOPE_LOCALS, "locals", 0},
      {"Globals", DBG_SCOPE_GLOBALS, NULL, 0},
      {"Modules", DBG_SCOPE_MODULES, NULL, 0},
  };
  for (int i = 0; i < 3; i++) {
    int ref = dbg_session_scope_ref(d->session, frame_id, sc[i].kind);
    jw_begin_obj(&w);
    jw_kv_str(&w, "name", sc[i].name);
    jw_kv_int(&w, "variablesReference", ref);
    jw_kv_int(&w, "expensive", sc[i].expensive);
    if (sc[i].hint) jw_kv_str(&w, "presentationHint", sc[i].hint);
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "scopes", jw_data(&w));
  jw_free(&w);
}

static void send_variables_range(int req_seq, const DbgVarList *vl,
                                 long long start, long long count) {
  /* DAP `variables` paging: start/count slice the full list (count 0 or
   * absent means "the rest"). */
  long long from = start > 0 ? start : 0;
  long long to = vl->n;
  if (count > 0 && from + count < to) to = from + count;
  if (from > vl->n) from = vl->n;
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "variables");
  jw_begin_arr(&w);
  for (long long i = from; i < to; i++) {
    const DbgVariable *v = &vl->items[i];
    jw_begin_obj(&w);
    jw_kv_str(&w, "name", v->name ? v->name : "");
    jw_kv_str(&w, "value", v->value ? v->value : "");
    if (v->type && v->type[0]) jw_kv_str(&w, "type", v->type);
    jw_kv_int(&w, "variablesReference", v->variables_ref);
    if (v->named_count >= 0) jw_kv_int(&w, "namedVariables", v->named_count);
    if (v->indexed_count >= 0) jw_kv_int(&w, "indexedVariables", v->indexed_count);
    if (v->eval_name) jw_kv_str(&w, "evaluateName", v->eval_name);
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "variables", jw_data(&w));
  jw_free(&w);
}

static void build_variables(Dap *d, int req_seq, const Json *args) {
  int ref = (int)jint(args, "variablesReference", 0);
  long long start = jint(args, "start", 0);
  long long count = jint(args, "count", 0);
  DbgVarList vl;
  if (dbg_session_variables(d->session, ref, &vl) != 0) {
    dbg_varlist_free(&vl);
    send_error(req_seq, "variables", "invalid variablesReference %d", ref);
    return;
  }
  send_variables_range(req_seq, &vl, start, count);
  dbg_varlist_free(&vl);
}

static void format_eval_response(int req_seq, const DbgEvalResult *r) {
  if (r->ok) {
    JW w;
    jw_init(&w);
    jw_begin_obj(&w);
    jw_kv_str(&w, "result", r->value ? r->value : "");
    if (r->type && r->type[0]) jw_kv_str(&w, "type", r->type);
    jw_kv_int(&w, "variablesReference", r->variables_ref);
    jw_end_obj(&w);
    send_response(req_seq, "evaluate", jw_data(&w));
    jw_free(&w);
  } else {
    send_error(req_seq, "evaluate", "%s", r->error ? r->error : "evaluation failed");
  }
}

static void build_evaluate(Dap *d, int req_seq, const Json *args) {
  const char *expr = jstr(args, "expression");
  if (!expr) {
    send_error(req_seq, "evaluate", "missing expression");
    return;
  }
  const char *ctx = jstr(args, "context");
  int allow = 0;
  if (ctx && strcmp(ctx, "repl") == 0) allow = 1;
  if (ctx && strcmp(ctx, "clipboard") == 0) allow = 1;
  int frame_id = (int)jint(args, "frameId", 0);
  DbgEvalResult r;
  dbg_session_evaluate(d->session, frame_id, expr, allow, &r);
  format_eval_response(req_seq, &r);
  dbg_eval_result_free(&r);
}

static void build_set_variable(Dap *d, int req_seq, const Json *args) {
  int ref = (int)jint(args, "variablesReference", 0);
  const char *name = jstr(args, "name");
  const char *value = jstr(args, "value");
  if (!name || !value) {
    send_error(req_seq, "setVariable", "missing name or value");
    return;
  }
  DbgEvalResult r;
  dbg_session_set_variable(d->session, ref, name, value, &r);
  if (!r.ok) {
    send_error(req_seq, "setVariable", "%s", r.error ? r.error : "cannot set variable");
    dbg_eval_result_free(&r);
    return;
  }
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "value", r.value ? r.value : "");
  if (r.type && r.type[0]) jw_kv_str(&w, "type", r.type);
  jw_kv_int(&w, "variablesReference", 0);
  jw_end_obj(&w);
  send_response(req_seq, "setVariable", jw_data(&w));
  jw_free(&w);
  dbg_eval_result_free(&r);
}

static void build_set_expression(Dap *d, int req_seq, const Json *args) {
  const char *expr = jstr(args, "expression");
  const char *value = jstr(args, "value");
  int frame_id = (int)jint(args, "frameId", 0);
  if (!expr || !value) {
    send_error(req_seq, "setExpression", "missing expression or value");
    return;
  }
  Buf stmt;
  buf_init(&stmt);
  buf_printf(&stmt, "set %s to %s.", expr, value);
  DbgEvalResult r;
  dbg_session_evaluate(d->session, frame_id, stmt.data ? stmt.data : "", 1, &r);
  buf_free(&stmt);
  if (!r.ok) {
    send_error(req_seq, "setExpression", "%s", r.error ? r.error : "cannot assign");
    dbg_eval_result_free(&r);
    return;
  }
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "value", r.value ? r.value : "");
  if (r.type && r.type[0]) jw_kv_str(&w, "type", r.type);
  jw_kv_int(&w, "variablesReference", 0);
  jw_end_obj(&w);
  send_response(req_seq, "setExpression", jw_data(&w));
  jw_free(&w);
  dbg_eval_result_free(&r);
}

/* ---- breakpoints ------------------------------------------------------ */

static void send_breakpoint_obj(JW *w, int id, int verified, int line,
                                const char *msg, const char *source_path) {
  jw_begin_obj(w);
  jw_kv_bool(w, "verified", verified);
  if (line > 0) jw_kv_int(w, "line", line);
  if (source_path) {
    jw_key(w, "source");
    jw_begin_obj(w);
    jw_kv_str(w, "path", source_path);
    jw_end_obj(w);
  }
  if (msg) jw_kv_str(w, "message", msg);
  jw_kv_int(w, "id", id);
  jw_end_obj(w);
}

static void build_set_source_breakpoints(Dap *d, int req_seq, const Json *args) {
  const char *src = NULL;
  const Json *sobj = json_obj_get(args, "source");
  if (sobj) src = jstr(sobj, "path");
  if (!src) {
    send_error(req_seq, "setBreakpoints", "source.path is required");
    return;
  }
  const Json *bps = json_obj_get(args, "breakpoints");
  int n = 0;
  DbgSrcBpRequest *reqs = NULL;
  if (bps && bps->kind == JSON_ARR) {
    n = bps->u.arr.len;
    reqs = calloc((size_t)(n > 0 ? n : 1), sizeof(DbgSrcBpRequest));
    for (int i = 0; i < n; i++) {
      const Json *b = bps->u.arr.items[i];
      reqs[i].line = (int)jint(b, "line", 0);
      reqs[i].condition = jstr(b, "condition");
      reqs[i].hit_condition = jstr(b, "hitCondition");
      reqs[i].log_message = jstr(b, "logMessage");
    }
  } else {
    const Json *lines = json_obj_get(args, "lines");
    if (lines && lines->kind == JSON_ARR) {
      n = lines->u.arr.len;
      reqs = calloc((size_t)(n > 0 ? n : 1), sizeof(DbgSrcBpRequest));
      for (int i = 0; i < n; i++) {
        const Json *l = lines->u.arr.items[i];
        if (l->kind == JSON_NUM) reqs[i].line = (int)l->u.num;
      }
    }
  }
  char *norm = client_path(src);
  DbgBpResult *res = NULL;
  dbg_session_set_source_breakpoints(d->session, norm, reqs, n, &res);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "breakpoints");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    send_breakpoint_obj(&w, res ? res[i].id : 0, res ? res[i].verified : 0,
                        res ? res[i].line : reqs[i].line,
                        res ? res[i].message : NULL, norm);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "setBreakpoints", jw_data(&w));
  jw_free(&w);
  dbg_bp_results_free(res, n);
  free(reqs);
  free(norm);
}

static void build_set_function_breakpoints(Dap *d, int req_seq, const Json *args) {
  const Json *bps = json_obj_get(args, "breakpoints");
  int n = 0;
  DbgFuncBpRequest *reqs = NULL;
  if (bps && bps->kind == JSON_ARR && bps->u.arr.len > 0) {
    n = bps->u.arr.len;
    reqs = calloc((size_t)n, sizeof(DbgFuncBpRequest));
    for (int i = 0; i < n; i++) {
      const Json *b = bps->u.arr.items[i];
      const char *nm = jstr(b, "name");
      reqs[i].name = nm ? nm : "";
      reqs[i].condition = jstr(b, "condition");
      reqs[i].hit_condition = jstr(b, "hitCondition");
    }
  }
  DbgBpResult *res = NULL;
  dbg_session_set_function_breakpoints(d->session, reqs, n, &res);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "breakpoints");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    send_breakpoint_obj(&w, res ? res[i].id : 0, res ? res[i].verified : 0,
                        res ? res[i].line : 0,
                        res ? res[i].message : NULL, NULL);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "setFunctionBreakpoints", jw_data(&w));
  jw_free(&w);
  dbg_bp_results_free(res, n);
  free(reqs);
}

static void build_set_instruction_breakpoints(Dap *d, int req_seq, const Json *args) {
  const Json *bps = json_obj_get(args, "breakpoints");
  int n = 0;
  DbgInsnBpRequest *reqs = NULL;
  if (bps && bps->kind == JSON_ARR && bps->u.arr.len > 0) {
    n = bps->u.arr.len;
    reqs = calloc((size_t)n, sizeof(DbgInsnBpRequest));
    for (int i = 0; i < n; i++) {
      const Json *b = bps->u.arr.items[i];
      reqs[i].instruction_ref = jstr(b, "instructionReference");
      reqs[i].offset = jint(b, "offset", 0);
      reqs[i].condition = jstr(b, "condition");
      reqs[i].hit_condition = jstr(b, "hitCondition");
    }
  }
  DbgBpResult *res = NULL;
  dbg_session_set_instruction_breakpoints(d->session, reqs, n, &res);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "breakpoints");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    send_breakpoint_obj(&w, res ? res[i].id : 0, res ? res[i].verified : 0,
                        res ? res[i].line : 0,
                        res ? res[i].message : NULL, NULL);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "setInstructionBreakpoints", jw_data(&w));
  jw_free(&w);
  dbg_bp_results_free(res, n);
  free(reqs);
}

static void build_set_exception_breakpoints(Dap *d, int req_seq, const Json *args) {
  int uncaught = 0, raised = 0;
  const Json *filters = json_obj_get(args, "filters");
  if (filters && filters->kind == JSON_ARR) {
    for (int i = 0; i < filters->u.arr.len; i++) {
      const Json *f = filters->u.arr.items[i];
      if (f->kind != JSON_STR) continue;
      if (strcmp(f->u.str, "uncaught") == 0) uncaught = 1;
      else if (strcmp(f->u.str, "raised") == 0) raised = 1;
      else if (strcmp(f->u.str, "all") == 0) raised = 1;
    }
  }
  const Json *opts = json_obj_get(args, "filterOptions");
  if (opts && opts->kind == JSON_ARR) {
    for (int i = 0; i < opts->u.arr.len; i++) {
      const Json *o = opts->u.arr.items[i];
      const char *id = jstr(o, "filterId");
      if (!id) continue;
      if (strcmp(id, "uncaught") == 0) uncaught = 1;
      else if (strcmp(id, "raised") == 0 || strcmp(id, "all") == 0) raised = 1;
    }
  }
  dbg_session_set_exception_filters(d->session, uncaught, raised);
  const char *body = "{\"breakpoints\":[]}";
  send_response(req_seq, "setExceptionBreakpoints", body);
}

static void build_breakpoint_locations(Dap *d, int req_seq, const Json *args) {
  const char *src = NULL;
  const Json *sobj = json_obj_get(args, "source");
  if (sobj) src = jstr(sobj, "path");
  int line = (int)jint(args, "line", 0);
  /* Real locations from the compiled program's line tables (see
   * dbg_session_breakpoint_locations): the first executable line in the
   * file at or after the requested line, or none. */
  int *lines = NULL;
  int n = src ? dbg_session_breakpoint_locations(d->session, src, line, &lines) : 0;
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "breakpoints");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    jw_begin_obj(&w);
    jw_kv_int(&w, "line", lines[i]);
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "breakpointLocations", jw_data(&w));
  jw_free(&w);
  free(lines);
}

/* ---- sources / disassembly ------------------------------------------- */

static void build_loaded_sources(Dap *d, int req_seq) {
  char **paths = NULL;
  int n = 0;
  dbg_session_sources(d->session, &paths, &n);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "sources");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    jw_begin_obj(&w);
    if (strncmp(paths[i], "std:", 4) == 0 || paths[i][0] == '<') {
      jw_kv_str(&w, "name", paths[i]);
    } else {
      const char *base = strrchr(paths[i], '/');
      jw_kv_str(&w, "path", paths[i]);
      jw_kv_str(&w, "name", base ? base + 1 : paths[i]);
    }
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "loadedSources", jw_data(&w));
  jw_free(&w);
  dbg_session_free_sources(paths, n);
}

static void build_source(Dap *d, int req_seq, const Json *args) {
  const Json *sobj = json_obj_get(args, "source");
  const char *path = sobj ? jstr(sobj, "path") : NULL;
  if (!path) path = jstr(args, "sourceReference");
  if (!path) {
    send_error(req_seq, "source", "source.path is required");
    return;
  }
  char *resolved = NULL;
  char *text = dbg_session_source_text(d->session, path, &resolved);
  if (!text) {
    send_error(req_seq, "source", "cannot read source '%s'", path);
    free(resolved);
    return;
  }
  const char *mime = "pooria";
  if (strncmp(path, "std:", 4) == 0) mime = "pooria";
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "content", text);
  jw_kv_str(&w, "mimeType", "text/x-pooria");
  (void)mime;
  jw_end_obj(&w);
  send_response(req_seq, "source", jw_data(&w));
  jw_free(&w);
  free(text);
  free(resolved);
}

static void build_disassemble(Dap *d, int req_seq, const Json *args) {
  const char *ref = jstr(args, "memoryReference");
  long long byte_off = jint(args, "offset", 0);
  long long insn_off = jint(args, "instructionOffset", 0);
  int count = (int)jint(args, "instructionCount", 10);
  if (count <= 0) count = 10;
  DbgInsn *ins = NULL;
  int n = dbg_session_disassemble(d->session, ref, byte_off, insn_off, count, &ins);
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_key(&w, "instructions");
  jw_begin_arr(&w);
  for (int i = 0; i < n; i++) {
    DbgInsn *di = &ins[i];
    jw_begin_obj(&w);
    char addr[64];
    snprintf(addr, sizeof addr, "%d:%d", di->proto_idx, di->offset);
    jw_kv_str(&w, "address", addr);
    jw_kv_str(&w, "instruction", di->text ? di->text : "");
    jw_kv_str(&w, "instructionBytes", di->bytes ? di->bytes : "");
    jw_kv_int(&w, "instructionOffset", di->offset);
    jw_kv_int(&w, "line", di->line);
    if (di->file) {
      jw_key(&w, "location");
      jw_begin_obj(&w);
      jw_kv_int(&w, "line", di->line);
      jw_key(&w, "source");
      jw_begin_obj(&w);
      jw_kv_str(&w, "path", di->file);
      jw_end_obj(&w);
      jw_end_obj(&w);
    }
    jw_end_obj(&w);
  }
  jw_end_arr(&w);
  jw_end_obj(&w);
  send_response(req_seq, "disassemble", jw_data(&w));
  jw_free(&w);
  dbg_session_free_insns(ins, n);
}

static void build_exception_info(Dap *d, int req_seq) {
  const DbgStopInfo *info = dbg_session_stop_info(d->session);
  if (!info || !info->is_exception) {
    send_error(req_seq, "exceptionInfo", "the program is not stopped on an exception");
    return;
  }
  JW w;
  jw_init(&w);
  jw_begin_obj(&w);
  jw_kv_str(&w, "exceptionId", info->exc_kind ? info->exc_kind : "error");
  jw_kv_str(&w, "description", info->exc_message ? info->exc_message : "");
  jw_kv_str(&w, "breakMode", info->exc_will_be_caught ? "always" : "unhandled");
  jw_key(&w, "details");
  jw_begin_obj(&w);
  jw_kv_str(&w, "message", info->exc_message ? info->exc_message : "");
  jw_kv_str(&w, "typeName", info->exc_kind ? info->exc_kind : "Error");
  jw_end_obj(&w);
  jw_end_obj(&w);
  send_response(req_seq, "exceptionInfo", jw_data(&w));
  jw_free(&w);
}

/* ---- execution control ------------------------------------------------ */

static void request_continue(Dap *d, int req_seq, const Json *args) {
  (void)args;
  send_response(req_seq, "continue", "{\"allThreadsContinued\":true}");
  dbg_session_resume_continue(d->session);
  g_resume_requested = 1;
}

static void request_step(Dap *d, int req_seq, const char *cmd,
                         const Json *args, int step_kind) {
  const char *gran = jstr(args, "granularity");
  int instr = gran && strcmp(gran, "instruction") == 0;
  send_response(req_seq, cmd, NULL);
  if (instr && (step_kind == 0 || step_kind == 1)) {
    dbg_session_resume_step(d->session, DBG_STEP_INSTR);
  } else if (step_kind == 0) {
    dbg_session_resume_step(d->session, DBG_STEP_IN);
  } else if (step_kind == 1) {
    dbg_session_resume_step(d->session, DBG_STEP_OVER);
  } else {
    dbg_session_resume_step(d->session, DBG_STEP_OUT);
  }
  g_resume_requested = 1;
}

static void handle_launch(Dap *d, int req_seq, const Json *args) {
  const char *program = jstr(args, "program");
  if (!program) program = jstr(args, "programPath");
  if (!program) {
    send_error(req_seq, "launch", "missing 'program' in launch arguments");
    return;
  }
  char *norm = client_path(program);
  const char *stdin_path = jstr(args, "stdin");
  char *stdin_norm = stdin_path ? client_path(stdin_path) : NULL;
  char *err = NULL;
  if (dbg_session_set_program(d->session, norm, stdin_norm, &err) != 0) {
    send_error(req_seq, "launch", "%s", err ? err : "cannot open program");
    free(err);
    free(norm);
    free(stdin_norm);
    return;
  }
  if (jbool(args, "stopOnEntry", 0)) dbg_session_set_stop_on_entry(d->session, 1);
  char *cerr = NULL;
  if (dbg_session_compile(d->session, &cerr) != 0) {
    send_error(req_seq, "launch", "%s", cerr ? cerr : "compilation failed");
    free(cerr);
    free(norm);
    free(stdin_norm);
    return;
  }
  free(cerr);
  d->launched = 1;
  send_response(req_seq, "launch", NULL);
  /* initialize event is sent before launch is answered; done after. */
  free(norm);
  free(stdin_norm);
}

static void handle_configuration_done(Dap *d, int req_seq) {
  d->configured = 1;
  send_response(req_seq, "configurationDone", NULL);
  g_resume_requested = 1;
}

static void handle_initialize(Dap *d, int req_seq, const Json *args) {
  (void)d;
  (void)args;
  send_response(req_seq, "initialize",
                "{\"supportsConfigurationDoneRequest\":true,"
                "\"supportsFunctionBreakpoints\":true,"
                "\"supportsConditionalBreakpoints\":true,"
                "\"supportsHitConditionalBreakpoints\":true,"
                "\"supportsLogPoints\":true,"
                "\"supportsEvaluateForHovers\":true,"
                "\"supportsSetVariable\":true,"
                "\"supportsSetExpression\":true,"
                "\"supportsExceptionInfoRequest\":true,"
                "\"supportsExceptionFilterOptions\":true,"
                "\"supportsBreakpointLocationsRequest\":true,"
                "\"supportsTerminateRequest\":true,"
                "\"supportsRestartRequest\":true,"
                "\"supportsDisassembleRequest\":true,"
                "\"supportsInstructionBreakpoints\":true,"
                "\"supportsSteppingGranularity\":true,"
                "\"supportsLoadedSourcesRequest\":true,"
                "\"supportsSingleThreadExecutionRequests\":false}");
  send_event("initialized", NULL);
}

static void handle_attach(Dap *d, int req_seq, const Json *args) {
  /* Attach behaves like launch: the debuggee is the .pooria program. */
  handle_launch(d, req_seq, args);
}

static void handle_restart(Dap *d, int req_seq, const Json *args) {
  (void)args;
  dbg_session_request_restart(d->session);
  send_response(req_seq, "restart", NULL);
  g_resume_requested = 1;
}

static void handle_terminate(Dap *d, int req_seq) {
  send_response(req_seq, "terminate", NULL);
  dbg_session_request_terminate(d->session, 0);
  g_resume_requested = 1;
}

static void handle_disconnect(Dap *d, int req_seq, const Json *args) {
  d->disconnect_terminate = jbool(args, "terminateDebuggee", 1);
  d->terminating = 1;
  if (d->disconnect_terminate) dbg_session_request_terminate(d->session, 0);
  send_response(req_seq, "disconnect", NULL);
  g_resume_requested = 1;
}

static void handle_pause(Dap *d, int req_seq) {
  dbg_session_request_pause(d->session);
  send_response(req_seq, "pause", NULL);
}

static void handle_message(const char *body) {
  Dap *d = G;
  char perr[256];
  Json *root = json_parse(body, strlen(body), perr, sizeof perr);
  if (!root || root->kind != JSON_OBJ) {
    send_error(0, "unknown", "malformed JSON message: %s", perr);
    if (root) json_free(root);
    return;
  }
  int req_seq = (int)jint(root, "seq", 0);
  const char *cmd = jstr(root, "command");
  const char *type = jstr(root, "type");
  const Json *args = json_obj_get(root, "arguments");
  if (!cmd) {
    send_error(req_seq, "unknown", "missing command");
    json_free(root);
    return;
  }
  if (type && strcmp(type, "request") != 0) {
    json_free(root);
    return;
  }
  if (strcmp(cmd, "initialize") == 0) handle_initialize(d, req_seq, args);
  else if (strcmp(cmd, "launch") == 0) handle_launch(d, req_seq, args);
  else if (strcmp(cmd, "attach") == 0) handle_attach(d, req_seq, args);
  else if (strcmp(cmd, "setBreakpoints") == 0) build_set_source_breakpoints(d, req_seq, args);
  else if (strcmp(cmd, "setFunctionBreakpoints") == 0) build_set_function_breakpoints(d, req_seq, args);
  else if (strcmp(cmd, "setInstructionBreakpoints") == 0) build_set_instruction_breakpoints(d, req_seq, args);
  else if (strcmp(cmd, "setExceptionBreakpoints") == 0) build_set_exception_breakpoints(d, req_seq, args);
  else if (strcmp(cmd, "breakpointLocations") == 0) build_breakpoint_locations(d, req_seq, args);
  else if (strcmp(cmd, "configurationDone") == 0) handle_configuration_done(d, req_seq);
  else if (strcmp(cmd, "threads") == 0) build_threads(req_seq);
  else if (strcmp(cmd, "stackTrace") == 0) build_stack_trace(d, req_seq, args);
  else if (strcmp(cmd, "scopes") == 0) build_scopes(d, req_seq, args);
  else if (strcmp(cmd, "variables") == 0) build_variables(d, req_seq, args);
  else if (strcmp(cmd, "evaluate") == 0) build_evaluate(d, req_seq, args);
  else if (strcmp(cmd, "setVariable") == 0) build_set_variable(d, req_seq, args);
  else if (strcmp(cmd, "setExpression") == 0) build_set_expression(d, req_seq, args);
  else if (strcmp(cmd, "source") == 0) build_source(d, req_seq, args);
  else if (strcmp(cmd, "loadedSources") == 0) build_loaded_sources(d, req_seq);
  else if (strcmp(cmd, "disassemble") == 0) build_disassemble(d, req_seq, args);
  else if (strcmp(cmd, "exceptionInfo") == 0) build_exception_info(d, req_seq);
  else if (strcmp(cmd, "continue") == 0) request_continue(d, req_seq, args);
  else if (strcmp(cmd, "next") == 0) request_step(d, req_seq, "next", args, 1);
  else if (strcmp(cmd, "stepIn") == 0) request_step(d, req_seq, "stepIn", args, 0);
  else if (strcmp(cmd, "stepOut") == 0) request_step(d, req_seq, "stepOut", args, 2);
  else if (strcmp(cmd, "pause") == 0) handle_pause(d, req_seq);
  else if (strcmp(cmd, "terminate") == 0) handle_terminate(d, req_seq);
  else if (strcmp(cmd, "restart") == 0) handle_restart(d, req_seq, args);
  else if (strcmp(cmd, "disconnect") == 0) handle_disconnect(d, req_seq, args);
  else {
    send_error(req_seq, cmd, "unsupported request '%s'", cmd);
  }
  json_free(root);
}

static void pump_requests(int timeout_ms) {
  Dap *d = G;
  for (;;) {
    char *body = NULL;
    int got = dap_reader_next(&d->reader, timeout_ms, &body);
    if (got != 1) break;
    handle_message(body);
    free(body);
    timeout_ms = 0;
    if (d->terminating) break;
  }
}

/* ================= main loop =========================================== */

static int dap_main_loop(Dap *d) {
  /* The session runs synchronously; requests arriving before launch are
   * handled in the pre-launch loop. After launch/configurationDone, the
   * program runs and the wait callback pumps requests while stopped. */
  int launched = 0;
  while (!launched && !d->terminating) {
    char *body = NULL;
    int got = dap_reader_next(&d->reader, -1, &body);
    if (got != 1) {
      d->terminating = 1;
      break;
    }
    handle_message(body);
    free(body);
    if (d->launched && d->configured) launched = 1;
  }
  if (d->terminating) return 0;
  if (!d->launched) return 0;

  int had_error = 0;
  int code = dbg_session_run(d->session, &had_error);
  if (d->run_outcome_valid) {
    code = d->run_exit_code;
    had_error = d->run_had_error;
  }
  if (!d->terminating) {
    char body[128];
    snprintf(body, sizeof body, "{\"exitCode\":%d}", code);
    send_event("exited", body);
    send_event("terminated", NULL);
    /* Stay alive until the client disconnects (or closes the pipe) so late
     * requests such as disconnect or terminate are answered. */
    while (!d->terminating) {
      char *msg = NULL;
      int got = dap_reader_next(&d->reader, 500, &msg);
      if (got == 1) {
        handle_message(msg);
        free(msg);
        continue;
      }
      if (got < 0) break;
    }
  }
  return 0;
}

static Dap g_dap;

int dbg_dap_run_argv(int argc, char **argv) {
  Dap *d = &g_dap;
  memset(d, 0, sizeof *d);
  d->session = dbg_session_new();
  dap_reader_init(&d->reader);
  G = d;
  g_resume_requested = 0;
  if (!d->session) return 1;
  DbgFrontend fe;
  memset(&fe, 0, sizeof fe);
  fe.ud = d;
  fe.output = on_output;
  fe.stopped = on_stopped;
  fe.continued = on_continued;
  fe.terminated = on_terminated;
  fe.breakpoints = on_bp_change;
  fe.poll = on_poll;
  fe.wait = on_wait;
  dbg_session_set_frontend(d->session, &fe);
  /* Optional program given on the command line (for simple clients). */
  if (argc > 0 && argv && argv[0]) {
    char *err = NULL;
    char *norm = client_path(argv[0]);
    dbg_session_set_program(d->session, norm, NULL, &err);
    free(norm);
    free(err);
  }
  int rc = dap_main_loop(d);
  dbg_session_set_frontend(d->session, NULL);
  dbg_session_free(d->session);
  dap_reader_free(&d->reader);
  G = NULL;
  return rc;
}

int dbg_dap_run(void) { return dbg_dap_run_argv(0, NULL); }
