#ifndef POR_COMPILE_H
#define POR_COMPILE_H
/* The POORIA compilation driver: source -> lexer -> parser -> sema ->
 * IR -> bytecode image, with a module graph (imports resolved on demand,
 * cycle detection, dependency-first ordering).
 *
 * A CompileSession owns the arena, the image and the module table; the
 * REPL keeps one session alive across snippets so globals persist.
 */

#include "ast.h"
#include "bc.h"
#include "sema.h"

/* Collector called by the compiler for each compiled unit when a debugger
 * is attached (see runtime/dbg/dbg_info.c). Fills `info` with source-level
 * debug information for the protos [init_proto, image->n_protos). */
typedef void (*DbgCollectFn)(void *info, Arena *a, Node *program,
                             ModuleInfo *mod, Image *im, int init_proto,
                             const char *file);

typedef struct CompileSession {
  Arena a;
  Arena a_round;      /* per-snippet AST arena: reset by cs_end_round so a
                         long REPL session grows only with declarations */
  DiagList errs;
  Image img;
  Vec modules;        /* ModuleInfo* in registration (init) order */
  Vec loading;        /* char* keys currently being compiled (cycles) */
  Vec sources;        /* Source* owned by this session; cs_end_round drops
                         them once a snippet's diagnostics are done */
  int entry_module;   /* index of the main module (-1 yet) */
  int next_global;    /* REPL: next free global slot of the main module */
  char *from_dir;     /* directory for resolving relative imports */
  int repl_print;     /* mark the last top-level expression for printing */
  /* Debugger integration: when dbg_collect is set, it is called once per
   * compiled unit with the annotated AST right after codegen. The `por`
   * CLI leaves both fields zero. */
  void *dbg_info;
  DbgCollectFn dbg_collect;
} CompileSession;

void cs_init(CompileSession *cs);
void cs_free(CompileSession *cs);
void cs_clear_errors(CompileSession *cs);

/* End one REPL snippet round: clear diagnostics, release the round's
 * source texts and reset the per-round AST arena. Persistent state
 * (symbols, globals, image) lives in `a` and is untouched. Dead AST
 * nodes from earlier rounds may reference released source names; they
 * are never read again. */
void cs_end_round(CompileSession *cs);

/* Compile a complete program from a file. Returns &cs->img (verified)
 * or NULL with diagnostics in cs->errs and *err set. */
Image *cs_compile_file(CompileSession *cs, const char *path, char **err);

/* Compile a REPL snippet against the session's persistent main module.
 * Returns &cs->img (verified) or NULL. */
Image *cs_compile_snippet(CompileSession *cs, const char *source, char **err);

/* Compile a standalone program from a string (tests). */
Image *cs_compile_string(CompileSession *cs, const char *name,
                         const char *source, char **err);

#endif
