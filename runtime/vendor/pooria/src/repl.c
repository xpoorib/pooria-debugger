/* The POORIA interactive REPL. One CompileSession and one VM live for the
 * whole session, so declarations persist between snippets (the VM is
 * index-based precisely so image growth between snippets is safe).
 */

#include "compile.h"
#include "vm.h"
#include <ctype.h>

static int only_whitespace(const char *s) {
  while (*s) {
    if (!isspace((unsigned char)*s)) return 0;
    s++;
  }
  return 1;
}

static void repl_help(void) {
  printf("commands:\n"
         "  :help        show this help\n"
         "  :quit, :q    leave the REPL\n"
         "enter POORIA statements ending with '.'; expressions print their value.\n");
}

void repl_run(void) {
  printf("pooria %s - interactive REPL (:help, :q)\n", POR_VERSION);

  CompileSession cs;
  cs_init(&cs);
  cs.repl_print = 1;
  VM *vm = NULL;
  char *last_err = NULL;

  static char prog[262144];
  prog[0] = 0;
  char line[4096];

  for (;;) {
    printf("%s", prog[0] ? "...     " : "por> ");
    fflush(stdout);
    if (!fgets(line, sizeof line, stdin)) {
      printf("\n");
      break;
    }
    size_t ll = strlen(line);
    if (strlen(prog) + ll >= sizeof prog) {
      printf("snippet too large\n");
      prog[0] = 0;
      continue;
    }
    memcpy(prog + strlen(prog), line, ll + 1);

    if (prog[0] == ':' && strlen(prog) < 64 &&
        (strstr(prog, "\n") != NULL || feof(stdin))) {
      /* command line */
      if (strncmp(prog, ":q", 2) == 0 || strncmp(prog, ":quit", 5) == 0) break;
      if (strncmp(prog, ":help", 5) == 0) { prog[0] = 0; repl_help(); continue; }
      printf("unknown command (try :help)\n");
      prog[0] = 0;
      continue;
    }
    if (only_whitespace(prog)) { prog[0] = 0; continue; }

    cs_end_round(&cs);
    free(last_err);
    last_err = NULL;
    Image *im = cs_compile_snippet(&cs, prog, &last_err);

    if (!im) {
      /* incomplete input? a single diagnostic mentioning end-of-file
       * means the parser hit EOF (keep reading). */
      if (cs.errs.len >= 1 && strstr(cs.errs.items[0].msg, "end of file")) continue;
      diags_print(&cs.errs, stderr);
      if (cs.errs.len == 0 && last_err)
        fprintf(stderr, "pooria: %s\n", last_err);
      prog[0] = 0;
      continue;
    }

    /* first snippet creates the VM */
    if (!vm) {
      char *verr = NULL;
      vm = vm_create(im, &verr);
      if (!vm) {
        fprintf(stderr, "pooria: %s\n", verr ? verr : "vm init failed");
        free(verr);
        prog[0] = 0;
        continue;
      }
      free(verr);
    }
    int eglobals = im->modules[cs.entry_module].n_globals;
    char *gerr = NULL;
    if (vm_ensure_globals(vm, cs.entry_module, eglobals, &gerr) != 0) {
      fprintf(stderr, "pooria: %s\n", gerr ? gerr : "globals");
      free(gerr);
      prog[0] = 0;
      continue;
    }
    char *runerr = NULL;
    int rc = vm_run_snippet(vm, cs.entry_module,
                            im->modules[cs.entry_module].init_proto, &runerr);
    if (rc != 0) {
      fprintf(stderr, "%s\n", runerr ? runerr : "runtime error");
      if (vm->exit_requested) {
        free(runerr);
        break;
      }
    }
    free(runerr);
    prog[0] = 0;
  }

  free(last_err);
  if (vm) vm_destroy(vm);
  cs_free(&cs);
}
