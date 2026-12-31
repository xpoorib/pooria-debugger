/* pordbg: the POORIA debugger.
 *
 *   pordbg [options] <program.pooria> [program args...]
 *   pordbg --dap [-- <program.pooria>]     speak DAP on stdin/stdout
 *
 * Options:
 *   -s, --stop-on-entry        stop at the first instruction
 *   -b, --break <spec>         breakpoint: <line>, <file>:<line> or <function>
 *   -i, --input <file>         feed <file> to the program's input()
 *       --dap                  DAP adapter mode (stdin/stdout)
 *       --version              print the version
 *   -h, --help                 this message
 */
#include "dbg_session.h"
#include "dbg_cli.h"
#include "dbg_dap.h"
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PORDBG_VERSION "0.1.0"

static void usage(FILE *f) {
  fputs(
      "usage:\n"
      "  pordbg [options] <program.pooria> [program args...]\n"
      "  pordbg --dap [-- <program.pooria>]\n"
      "\n"
      "options:\n"
      "  -s, --stop-on-entry     stop before the first instruction executes\n"
      "  -b, --break <spec>      break at <line>, <file>:<line> or <function>\n"
      "                          (may be repeated)\n"
      "  -i, --input <file>      read the program's input()/read_line() from <file>\n"
      "      --dap               run as a Debug Adapter Protocol server on stdin/stdout\n"
      "      --version           print version and exit\n"
      "  -h, --help              show this help\n"
      "\n"
      "Inside the debugger: type 'help', 'continue', 'next', 'step', 'print <expr>',\n"
      "'break <line>', 'bt', 'locals', 'list', 'quit'. Commands can be piped on stdin.\n",
      f);
}

int main(int argc, char **argv) {
  int dap_mode = 0, stop_on_entry = 0;
  int catch_uncaught = 0, catch_raised = 0;
  const char *input_path = NULL;
  const char *program = NULL;
  const char *breaks[64];
  int n_breaks = 0;

  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (dap_mode) {
      /* everything after --dap up to "--" is an optional program; keep it simple:
       * the first non-flag argument is the program */
      if (!program && a[0] != '-') program = a;
      continue;
    }
    if (strcmp(a, "--dap") == 0) { dap_mode = 1; continue; }
    if (strcmp(a, "-s") == 0 || strcmp(a, "--stop-on-entry") == 0) { stop_on_entry = 1; continue; }
    if (strcmp(a, "--version") == 0) { printf("pordbg %s\n", PORDBG_VERSION); return 0; }
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { usage(stdout); return 0; }
    if (strcmp(a, "-b") == 0 || strcmp(a, "--break") == 0) {
      if (i + 1 >= argc) { fprintf(stderr, "pordbg: %s needs an argument\n", a); return 2; }
      if (n_breaks < 64) breaks[n_breaks++] = argv[++i];
      continue;
    }
    if (strcmp(a, "--catch") == 0) {
      if (i + 1 >= argc) { fprintf(stderr, "pordbg: %s needs an argument\n", a); return 2; }
      const char *f = argv[++i];
      if (strcmp(f, "uncaught") == 0) catch_uncaught = 1;
      else if (strcmp(f, "raised") == 0) catch_raised = 1;
      else if (strcmp(f, "all") == 0) { catch_uncaught = 1; catch_raised = 1; }
      else if (strcmp(f, "none") == 0) { catch_uncaught = 0; catch_raised = 0; }
      else { fprintf(stderr, "pordbg: unknown --catch filter '%s'\n", f); return 2; }
      continue;
    }
    if (strcmp(a, "-i") == 0 || strcmp(a, "--input") == 0) {
      if (i + 1 >= argc) { fprintf(stderr, "pordbg: %s needs an argument\n", a); return 2; }
      input_path = argv[++i];
      continue;
    }
    if (strcmp(a, "--") == 0) { i++; break; }
    if (a[0] == '-' && a[1]) {
      fprintf(stderr, "pordbg: unknown option '%s'\n", a);
      usage(stderr);
      return 2;
    }
    if (!program) { program = a; continue; }
    /* program arguments are unused by POORIA programs for now; ignore */
  }

  if (dap_mode) {
    if (program) return dbg_dap_run_argv(1, (char **)&program);
    return dbg_dap_run();
  }

  if (!program) {
    fprintf(stderr, "pordbg: no program given\n");
    usage(stderr);
    return 2;
  }

  DbgSession *s = dbg_session_new();
  if (!s) {
    fprintf(stderr, "pordbg: out of memory\n");
    return 1;
  }
  char *err = NULL;
  if (dbg_session_set_program(s, program, input_path, &err) != 0) {
    fprintf(stderr, "pordbg: %s\n", err ? err : "cannot open program");
    free(err);
    dbg_session_free(s);
    return 2;
  }
  if (dbg_session_compile(s, &err) != 0) {
    fprintf(stderr, "%s", err ? err : "pordbg: compilation failed\n");
    if (err && err[strlen(err) - 1] != '\n') fputc('\n', stderr);
    free(err);
    dbg_session_free(s);
    return 2;
  }
  for (int i = 0; i < n_breaks; i++)
    dbg_cli_add_breakpoint(s, breaks[i]);
  if (stop_on_entry) dbg_session_set_stop_on_entry(s, 1);
  if (catch_uncaught || catch_raised)
    dbg_session_set_exception_filters(s, catch_uncaught, catch_raised);
  int code = dbg_cli_run(s);
  dbg_session_free(s);
  return code;
}
