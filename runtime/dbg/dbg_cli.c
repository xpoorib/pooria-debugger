/* Terminal debugger frontend for POORIA (see dbg_cli.h).
 *
 * The session runs the program on the main thread; while stopped it calls
 * wait(), which reads commands from stdin until a resuming command. This
 * makes the debugger scriptable: pipe commands into `pordbg -s prog.pooria`. */
#include "dbg_cli.h"
#include "dbg_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <signal.h>

#ifdef _WIN32
#include <io.h>
#define CLI_ISATTY _isatty
#else
#include <unistd.h>
#define CLI_ISATTY isatty
#endif

typedef struct {
  DbgSession *s;
  int interactive;
  int last_frame;
  int stop_count;
} Cli;

static Cli *C;

static void cli_out(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stdout, fmt, ap);
  va_end(ap);
  fflush(stdout);
}

void dbg_cli_help(void) {
  fputs(
      "commands:\n"
      "  continue, c            resume execution\n"
      "  next, n                step over one source line\n"
      "  step, s                step into a call\n"
      "  finish, f              run until the current function returns\n"
      "  break <line>           break at a line of the program\n"
      "  break <file>:<line>    break at file:line\n"
      "  break <function>       break at a function (by name)\n"
      "  condition <id> <expr>  stop only when <expr> is true\n"
      "  info breakpoints, bps  list breakpoints\n"
      "  delete <id>            delete a breakpoint\n"
      "  catch [filter]         stop on exceptions: uncaught, raised, all, none\n"
      "                         (no argument shows the current setting)\n"
      "  (Ctrl-C while the program is running pauses it, like gdb)\n"
      "  bt, backtrace          print the call stack\n"
      "  frame <id>             select a stack frame for evaluation\n"
      "  print <expr>, p <expr> evaluate an expression in the selected frame\n"
      "  set <var> = <expr>     assign to a variable\n"
      "  locals                 list local variables of the selected frame\n"
      "  globals                list module globals\n"
      "  list, l                show source around the current line\n"
      "  dis                  disassemble at the stopped location\n"
      "  restart                restart the program\n"
      "  quit, q                quit the debugger\n",
      stdout);
  fflush(stdout);
}

/* ---- callbacks --------------------------------------------------------- */

static void on_output(void *ud, const char *text, int len, int category) {
  (void)ud;
  FILE *f = category == DBG_OUT_STDERR ? stderr : stdout;
  if (len > 0) fwrite(text, 1, (size_t)len, f);
  fflush(f);
}

static void print_source_line(const char *file, int line) {
  if (!file || line <= 0) return;
  char *text = dbg_session_source_text(C->s, file, NULL);
  if (!text) return;
  int ln = 1;
  const char *p = text;
  while (*p && ln < line) {
    const char *nl = strchr(p, '\n');
    if (!nl) break;
    p = nl + 1;
    ln++;
  }
  if (ln == line) {
    const char *e = strchr(p, '\n');
    int len = e ? (int)(e - p) : (int)strlen(p);
    if (len > 0 && p[len - 1] == '\r') len--;
    cli_out("%5d\t%.*s\n", line, len, p);
  }
  free(text);
}

static void cmd_bt(DbgSession *s) {
  DbgFrameInfo *fr = NULL;
  int n = dbg_session_stack(s, &fr);
  for (int i = 0; i < n; i++) {
    cli_out("#%-3d %s at %s:%d\n", fr[i].id, fr[i].name ? fr[i].name : "?",
            fr[i].source_name ? fr[i].source_name : "?", fr[i].line);
  }
  dbg_session_free_frames(fr, n);
}

static void list_locals(DbgSession *s, int frame_id) {
  int ref = dbg_session_scope_ref(s, frame_id, DBG_SCOPE_LOCALS);
  DbgVarList vl;
  if (dbg_session_variables(s, ref, &vl) != 0) {
    cli_out("(no local variables)\n");
    return;
  }
  for (int i = 0; i < vl.n; i++)
    cli_out("  %s = %s\t(%s)\n", vl.items[i].name, vl.items[i].value,
            vl.items[i].type ? vl.items[i].type : "");
  dbg_varlist_free(&vl);
}

static void list_globals(DbgSession *s, int frame_id) {
  int ref = dbg_session_scope_ref(s, frame_id, DBG_SCOPE_GLOBALS);
  DbgVarList vl;
  if (dbg_session_variables(s, ref, &vl) != 0) {
    cli_out("(no globals)\n");
    return;
  }
  for (int i = 0; i < vl.n; i++)
    cli_out("  %s = %s\t(%s)\n", vl.items[i].name, vl.items[i].value,
            vl.items[i].type ? vl.items[i].type : "");
  dbg_varlist_free(&vl);
}

static void list_breakpoints(DbgSession *s) {
  DbgBreakpoint *bps = NULL;
  int n = dbg_session_breakpoints(s, &bps);
  if (n == 0) {
    cli_out("(no breakpoints)\n");
    dbg_session_free_bp_list(bps, n);
    return;
  }
  for (int i = 0; i < n; i++) {
    DbgBreakpoint *b = &bps[i];
    if (b->is_function)
      cli_out("  #%d  function %s%s%s\n", b->id, b->func_name ? b->func_name : "?",
              b->verified ? "" : " (pending)",
              b->condition ? " [conditional]" : "");
    else if (b->is_instruction)
      cli_out("  #%d  instruction %s+%d%s\n", b->id,
              b->inst_ref ? b->inst_ref : "?", b->inst_off,
              b->verified ? "" : " (pending)");
    else
      cli_out("  #%d  %s:%d%s%s\n", b->id, b->file ? b->file : "?",
              b->actual_line ? b->actual_line : b->line,
              b->verified ? "" : " (pending)",
              b->condition ? " [conditional]" : "");
  }
  dbg_session_free_bp_list(bps, n);
}

static void cli_stopped(DbgSession *s, const DbgStopInfo *info) {
  C->stop_count++;
  C->last_frame = 1;
  const char *f = info->file ? info->file : (info->source_name ? info->source_name : "?");
  const char *what = "stopped";
  switch (info->reason) {
    case DBG_STOP_BREAKPOINT: what = "breakpoint"; break;
    case DBG_STOP_STEP: what = "step"; break;
    case DBG_STOP_EXCEPTION: what = "exception"; break;
    case DBG_STOP_PAUSE: what = "paused"; break;
    case DBG_STOP_ENTRY: what = "entry"; break;
    default: break;
  }
  cli_out("[%s] %s:%d in %s\n", what, f, info->line, info->func_name ? info->func_name : "?");
  if (info->reason == DBG_STOP_EXCEPTION) {
    cli_out("  %s: %s%s\n", info->exc_kind ? info->exc_kind : "error",
            info->exc_message ? info->exc_message : "",
            info->exc_will_be_caught ? " (will be caught)" : " (uncaught)");
  }
  if (info->file && info->line > 0) print_source_line(info->file, info->line);
  if (info->is_exception || info->reason != DBG_STOP_BREAKPOINT) {
    if (info->reason == DBG_STOP_EXCEPTION) cmd_bt(s);
  }
}

static void on_stopped(void *ud, const DbgStopInfo *info) {
  (void)ud;
  cli_stopped(C->s, info);
}

static void on_continued(void *ud) { (void)ud; }
/* Ctrl-C pause: the SIGINT handler only sets a flag (async-signal-safe);
 * the session poll callback (invoked from the VM tick hook while the
 * program runs) turns it into a real pause request, which the tick hook
 * honours by stopping before the next instruction. */
static volatile sig_atomic_t cli_pause_requested = 0;
static void cli_sigint_handler(int sig) {
  (void)sig;
  cli_pause_requested = 1;
}

static void on_poll(void *ud) {
  if (cli_pause_requested) {
    cli_pause_requested = 0;
    dbg_session_request_pause((DbgSession *)ud);
  }
}
static void on_bp_change(void *ud) { (void)ud; }
static void on_terminated(void *ud, int exit_code, int had_error) {
  (void)ud;
  if (had_error)
    cli_out("[program exited with an error, code %d]\n", exit_code);
  else
    cli_out("[program exited, code %d]\n", exit_code);
}

/* ---- command parsing --------------------------------------------------- */

static char *trim(char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  size_t n = strlen(s);
  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
    s[--n] = 0;
  return s;
}

static int all_digits(const char *s) {
  if (!s || !*s) return 0;
  while (*s) {
    if (*s < '0' || *s > '9') return 0;
    s++;
  }
  return 1;
}

/* Add a source breakpoint for `norm` line `line` without disturbing the
 * file's existing breakpoints (the session setter replaces a whole file's
 * set, which is the DAP contract). */
static int add_source_bp(DbgSession *s, const char *norm, int line,
                         const char *condition) {
  DbgBreakpoint *bps = NULL;
  int n = dbg_session_breakpoints(s, &bps);
  int keep = 0;
  for (int i = 0; i < n; i++)
    if (!bps[i].is_function && !bps[i].is_instruction && bps[i].file &&
        strcmp(bps[i].file, norm) == 0)
      keep++;
  DbgSrcBpRequest *reqs = calloc((size_t)(keep + 1), sizeof(DbgSrcBpRequest));
  int k = 0;
  for (int i = 0; i < n; i++)
    if (!bps[i].is_function && !bps[i].is_instruction && bps[i].file &&
        strcmp(bps[i].file, norm) == 0) {
      reqs[k].line = bps[i].line;
      reqs[k].condition = bps[i].condition;
      reqs[k].hit_condition = bps[i].hit_condition;
      reqs[k].log_message = bps[i].log_message;
      k++;
    }
  reqs[k].line = line;
  reqs[k].condition = condition;
  int total = k + 1;
  DbgBpResult *res = NULL;
  dbg_session_set_source_breakpoints(s, norm, reqs, total, &res);
  int ids[64];
  int verified = 0;
  if (total <= 64) {
    for (int i = 0; i < total; i++) ids[i] = res ? res[i].id : 0;
    verified = res ? res[total - 1].verified : 0;
  }
  (void)ids;
  if (res && !res[total - 1].verified)
    cli_out("breakpoint %d at %s:%d not verified%s%s\n", res[total - 1].id, norm, line,
            res[total - 1].message ? ": " : "",
            res[total - 1].message ? res[total - 1].message : "");
  else if (res)
    cli_out("breakpoint %d at %s:%d\n", res[total - 1].id, norm, res[total - 1].line);
  /* Keep the newest id printed last: the earlier ids were regenerated by the
   * setter, so report them too when more than one breakpoint exists. */
  dbg_bp_results_free(res, total);
  free(reqs);
  dbg_session_free_bp_list(bps, n);
  return verified;
}

static void add_function_bp(DbgSession *s, const char *name) {
  DbgBreakpoint *bps = NULL;
  int n = dbg_session_breakpoints(s, &bps);
  int keep = 0;
  for (int i = 0; i < n; i++)
    if (bps[i].is_function) keep++;
  DbgFuncBpRequest *reqs = calloc((size_t)(keep + 1), sizeof(DbgFuncBpRequest));
  int k = 0;
  for (int i = 0; i < n; i++)
    if (bps[i].is_function) {
      reqs[k].name = bps[i].func_name ? bps[i].func_name : "";
      reqs[k].condition = bps[i].condition;
      reqs[k].hit_condition = bps[i].hit_condition;
      k++;
    }
  reqs[k].name = name;
  int total = k + 1;
  DbgBpResult *res = NULL;
  dbg_session_set_function_breakpoints(s, reqs, total, &res);
  if (res && res[total - 1].verified)
    cli_out("breakpoint %d at function %s\n", res[total - 1].id, name);
  else
    cli_out("function breakpoint '%s' not verified%s%s\n", name,
            res && res[total - 1].message ? ": " : "",
            res && res[total - 1].message ? res[total - 1].message : "");
  dbg_bp_results_free(res, total);
  free(reqs);
  dbg_session_free_bp_list(bps, n);
}

int dbg_cli_add_breakpoint(DbgSession *s, const char *spec) {
  if (!spec || !*spec) return 0;
  const char *colon = strrchr(spec, ':');
  int line_style = 0;
  if (colon && all_digits(colon + 1)) line_style = 1;
  else if (!colon && all_digits(spec)) line_style = 1;
  if (line_style) {
    int line = atoi(colon ? colon + 1 : spec);
    const char *prog = dbg_session_program_path(s);
    char *file;
    if (colon && colon != spec) file = por_strndup(spec, (size_t)(colon - spec));
    else file = por_strdup(prog ? prog : "");
    char *norm = dbg_path_normalize(file);
    int ok = add_source_bp(s, norm, line, NULL);
    free(norm);
    free(file);
    return ok;
  }
  add_function_bp(s, spec);
  return 1;
}

static void cmd_break(DbgSession *s, char *arg) {
  dbg_cli_add_breakpoint(s, arg);
}

static void cmd_delete(DbgSession *s, char *arg) {
  if (!all_digits(arg)) {
    cli_out("usage: delete <id>\n");
    return;
  }
  int id = atoi(arg);
  if (dbg_session_delete_breakpoint(s, id)) cli_out("breakpoint %d deleted\n", id);
  else cli_out("no breakpoint %d\n", id);
}

static void cmd_condition(DbgSession *s, char *arg) {
  char *sp = arg;
  while (*sp && *sp != ' ' && *sp != '\t') sp++;
  size_t n = (size_t)(sp - arg);
  char idbuf[32];
  if (n == 0 || n >= sizeof idbuf) {
    cli_out("usage: condition <id> <expr>\n");
    return;
  }
  memcpy(idbuf, arg, n);
  idbuf[n] = 0;
  if (!all_digits(idbuf)) {
    cli_out("usage: condition <id> <expr>\n");
    return;
  }
  while (*sp == ' ' || *sp == '\t') sp++;
  int id = atoi(idbuf);
  DbgBreakpoint *bps = NULL;
  int nb = dbg_session_breakpoints(s, &bps);
  int src_line = 0;
  char *src_file = NULL;
  int found = 0;
  for (int i = 0; i < nb; i++) {
    if (bps[i].id != id) continue;
    found = 1;
    if (!bps[i].is_function && !bps[i].is_instruction && bps[i].file &&
        bps[i].line > 0) {
      src_line = bps[i].line;
      src_file = por_strdup(bps[i].file);
    }
    break;
  }
  dbg_session_free_bp_list(bps, nb);
  if (!found) {
    cli_out("no breakpoint %d\n", id);
    return;
  }
  if (src_file) {
    dbg_session_condition_source_bp(s, src_file, src_line, *sp ? sp : NULL);
    if (*sp) cli_out("condition: %s\n", sp);
    else cli_out("condition cleared\n");
    free(src_file);
    return;
  }
  if (dbg_session_set_breakpoint_condition(s, id, sp)) {
    if (*sp) cli_out("breakpoint %d condition: %s\n", id, sp);
    else cli_out("breakpoint %d condition cleared\n", id);
  } else {
    cli_out("no breakpoint %d\n", id);
  }
}

static void cli_print_eval(DbgSession *s, const char *expr, int allow) {
  DbgEvalResult r;
  dbg_session_evaluate(s, C->last_frame, expr, allow, &r);
  if (r.ok) {
    cli_out("%s\n", r.value ? r.value : "");
  } else {
    cli_out("error: %s\n", r.error ? r.error : "evaluation failed");
  }
  dbg_eval_result_free(&r);
}

static void cli_disassemble(DbgSession *s) {
  DbgFrameInfo *fr = NULL;
  int n = dbg_session_stack(s, &fr);
  if (n == 0) {
    dbg_session_free_frames(fr, n);
    cli_out("(no frame)\n");
    return;
  }
  const char *ref = fr[0].instruction_ref ? fr[0].instruction_ref : "0:0";
  DbgInsn *ins = NULL;
  int ni = dbg_session_disassemble(s, ref, 0, 0, 5, &ins);
  for (int i = 0; i < ni; i++)
    cli_out("  %d:%d\t[%d]\t%s\n", ins[i].proto_idx, ins[i].offset, ins[i].line,
            ins[i].text ? ins[i].text : "");
  dbg_session_free_insns(ins, ni);
  dbg_session_free_frames(fr, n);
}

static void cli_list(DbgSession *s) {
  const DbgStopInfo *info = dbg_session_stop_info(s);
  const char *file = info && info->file ? info->file : dbg_session_program_path(s);
  int line = info ? info->line : 1;
  char *text = dbg_session_source_text(s, file, NULL);
  if (!text) {
    cli_out("(no source)\n");
    return;
  }
  int start = line - 2;
  if (start < 1) start = 1;
  int end = line + 6;
  int ln = 1;
  const char *p = text;
  while (*p && ln <= end) {
    const char *e = strchr(p, '\n');
    int len = e ? (int)(e - p) : (int)strlen(p);
    if (ln >= start) cli_out("%s%5d\t%.*s\n", ln == line ? ">" : " ", ln, len, p);
    if (!e) break;
    p = e + 1;
    ln++;
  }
  free(text);
}

static void cli_set(DbgSession *s, char *arg) {
  /* forms: "set <name> = <expr>" or "set <name> to <expr>" */
  char *eq = strchr(arg, '=');
  char *to = strstr(arg, " to ");
  char *sep = NULL;
  const char *rhs = NULL;
  if (eq) {
    sep = eq;
    rhs = eq + 1;
  } else if (to) {
    sep = to;
    rhs = to + 4;
  }
  if (!sep) {
    cli_out("usage: set <var> = <expr>\n");
    return;
  }
  char *name = arg;
  while (sep > name && (sep[-1] == ' ' || sep[-1] == '\t')) sep--;
  *sep = 0;
  name = trim(name);
  rhs = trim((char *)rhs);
  Buf stmt;
  buf_init(&stmt);
  buf_printf(&stmt, "set %s to %s.", name, rhs);
  DbgEvalResult r;
  dbg_session_evaluate(s, C->last_frame, stmt.data ? stmt.data : "", 1, &r);
  buf_free(&stmt);
  if (!r.ok) {
    cli_out("error: %s\n", r.error ? r.error : "cannot assign");
    dbg_eval_result_free(&r);
    return;
  }
  dbg_eval_result_free(&r);
  /* report the new value as the program now sees it */
  dbg_session_evaluate(s, C->last_frame, name, 0, &r);
  if (r.ok) cli_out("%s = %s\n", name, r.value ? r.value : "");
  dbg_eval_result_free(&r);
}

static char *read_line_stdin(void) {
  static char buf[4096];
  for (;;) {
    if (fgets(buf, sizeof buf, stdin)) return trim(buf);
    if (errno == EINTR) {
      /* Interrupted by SIGINT while stopped at the prompt: not a pause
       * (the program is already stopped), just re-read the command. */
      cli_pause_requested = 0;
      clearerr(stdin);
      continue;
    }
    return NULL;
  }
}

static void cmd_catch(DbgSession *s, char *arg) {
  if (!arg || !*arg) {
    cli_out("exception breakpoints: uncaught=%s raised=%s\n",
            dbg_session_exception_uncaught(s) ? "on" : "off",
            dbg_session_exception_raised(s) ? "on" : "off");
    return;
  }
  if (strcmp(arg, "uncaught") == 0)
    dbg_session_set_exception_filters(s, 1, 0);
  else if (strcmp(arg, "raised") == 0)
    dbg_session_set_exception_filters(s, 0, 1);
  else if (strcmp(arg, "all") == 0)
    dbg_session_set_exception_filters(s, 1, 1);
  else if (strcmp(arg, "none") == 0)
    dbg_session_set_exception_filters(s, 0, 0);
  else {
    cli_out("usage: catch [uncaught|raised|all|none]\n");
    return;
  }
  cli_out("exception breakpoints: uncaught=%s raised=%s\n",
          dbg_session_exception_uncaught(s) ? "on" : "off",
          dbg_session_exception_raised(s) ? "on" : "off");
}

static DbgWaitResult cli_wait(void *ud) {
  DbgSession *s = ud;
  for (;;) {
    if (C->interactive) cli_out("(pordbg) ");
    char *line = read_line_stdin();
    if (!line) {
      cli_out("\n");
      return DBG_WAIT_RESUME;
    }
    if (!*line) continue;
    if (*line == '#' || *line == ';') continue; /* comment line */
    char cmd[64] = "";
    char *sp = line;
    while (*sp == ' ' || *sp == '\t') sp++;
    char *e = sp;
    while (*e && *e != ' ' && *e != '\t') e++;
    size_t cl = (size_t)(e - sp);
    if (cl >= sizeof cmd) cl = sizeof cmd - 1;
    memcpy(cmd, sp, cl);
    cmd[cl] = 0;
    char *arg = e;
    while (*arg == ' ' || *arg == '\t') arg++;
    arg = trim(arg);

    if (strcmp(cmd, "continue") == 0 || strcmp(cmd, "c") == 0) {
      dbg_session_resume_continue(s);
      return DBG_WAIT_RESUME;
    }
    if (strcmp(cmd, "next") == 0 || strcmp(cmd, "n") == 0) {
      dbg_session_resume_step(s, DBG_STEP_OVER);
      return DBG_WAIT_RESUME;
    }
    if (strcmp(cmd, "step") == 0 || strcmp(cmd, "s") == 0) {
      dbg_session_resume_step(s, DBG_STEP_IN);
      return DBG_WAIT_RESUME;
    }
    if (strcmp(cmd, "finish") == 0 || strcmp(cmd, "f") == 0) {
      dbg_session_resume_step(s, DBG_STEP_OUT);
      return DBG_WAIT_RESUME;
    }
    if (strcmp(cmd, "si") == 0 || strcmp(cmd, "stepi") == 0) {
      dbg_session_resume_step(s, DBG_STEP_INSTR);
      return DBG_WAIT_RESUME;
    }
    if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "q") == 0) {
      dbg_session_request_terminate(s, 0);
      return DBG_WAIT_TERMINATE;
    }
    if (strcmp(cmd, "restart") == 0) {
      dbg_session_request_restart(s);
      return DBG_WAIT_RESTART;
    }
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "h") == 0) {
      dbg_cli_help();
      continue;
    }
    if (strcmp(cmd, "bt") == 0 || strcmp(cmd, "backtrace") == 0 || strcmp(cmd, "where") == 0) {
      cmd_bt(s);
      continue;
    }
    if (strcmp(cmd, "print") == 0 || strcmp(cmd, "p") == 0 || strcmp(cmd, "eval") == 0 ||
        strcmp(cmd, "x") == 0) {
      if (!*arg) cli_out("usage: print <expr>\n");
      else cli_print_eval(s, arg, 0);
      continue;
    }
    if (strcmp(cmd, "set") == 0) {
      cli_set(s, arg);
      continue;
    }
    if (strcmp(cmd, "break") == 0 || strcmp(cmd, "b") == 0) {
      if (!*arg) list_breakpoints(s);
      else cmd_break(s, arg);
      continue;
    }
    if (strcmp(cmd, "delete") == 0 || strcmp(cmd, "d") == 0) {
      cmd_delete(s, arg);
      continue;
    }
    if (strcmp(cmd, "condition") == 0) {
      cmd_condition(s, arg);
      continue;
    }
    if (strcmp(cmd, "catch") == 0) {
      cmd_catch(s, arg);
      continue;
    }
    if (strcmp(cmd, "info") == 0 || strcmp(cmd, "i") == 0) {
      if (strcmp(arg, "breakpoints") == 0 || strcmp(arg, "b") == 0 || strcmp(arg, "bp") == 0)
        list_breakpoints(s);
      else if (strcmp(arg, "locals") == 0 || strcmp(arg, "l") == 0)
        list_locals(s, C->last_frame);
      else if (strcmp(arg, "globals") == 0 || strcmp(arg, "g") == 0)
        list_globals(s, C->last_frame);
      else if (strcmp(arg, "frame") == 0 || strcmp(arg, "f") == 0) {
        const DbgStopInfo *si = dbg_session_stop_info(s);
        if (si) cli_out("frame %d: %s at %s:%d\n", C->last_frame,
                        si->func_name ? si->func_name : "?",
                        si->source_name ? si->source_name : "?", si->line);
      } else cli_out("usage: info [breakpoints|locals|globals|frame]\n");
      continue;
    }
    if (strcmp(cmd, "locals") == 0) {
      list_locals(s, C->last_frame);
      continue;
    }
    if (strcmp(cmd, "globals") == 0) {
      list_globals(s, C->last_frame);
      continue;
    }
    if (strcmp(cmd, "frame") == 0) {
      if (all_digits(arg)) {
        C->last_frame = atoi(arg);
        cli_out("selected frame %d\n", C->last_frame);
      } else cli_out("usage: frame <id>\n");
      continue;
    }
    if (strcmp(cmd, "list") == 0 || strcmp(cmd, "l") == 0) {
      cli_list(s);
      continue;
    }
    if (strcmp(cmd, "dis") == 0 || strcmp(cmd, "disassemble") == 0) {
      cli_disassemble(s);
      continue;
    }
    cli_out("unknown command '%s' (try 'help')\n", cmd);
  }
}

int dbg_cli_run(DbgSession *s) {
  Cli cli;
  memset(&cli, 0, sizeof cli);
  cli.s = s;
  cli.interactive = CLI_ISATTY(0) ? 1 : 0;
  cli.last_frame = 1;
  C = &cli;
  DbgFrontend fe;
  memset(&fe, 0, sizeof fe);
  fe.ud = s;
  fe.output = on_output;
  fe.stopped = on_stopped;
  fe.continued = on_continued;
  fe.terminated = on_terminated;
  fe.breakpoints = on_bp_change;
  fe.poll = on_poll;
  fe.wait = cli_wait;
  dbg_session_set_frontend(s, &fe);
  cli_pause_requested = 0;
  void (*old_sigint)(int) = signal(SIGINT, cli_sigint_handler);
  int had_error = 0;
  int code = dbg_session_run(s, &had_error);
  signal(SIGINT, old_sigint ? old_sigint : SIG_DFL);
  dbg_session_set_frontend(s, NULL);
  C = NULL;
  return code;
}
