#ifndef POR_SEMA_H
#define POR_SEMA_H
/* POORIA semantic analyzer: symbol tables, scope resolution, type checking.
 *
 * After sema runs, every AST node carries the annotations codegen needs:
 *   - identifiers:  res (local/upval/global), slot, is_cell, sig, mod
 *   - declarations: slot (global/local), captured flags
 *   - functions:    FuncInfo (slot count, capture list, captured params)
 *   - expressions:  inferred Type
 */

#include "ast.h"

/* Prelude global slots (fixed in every module, see POR_N_PRELUDE):
 *   0 print  1 input  2 len  3 type_of  4 to_text  5 to_int  6 to_num
 *   7 assert */

int prelude_slot(const char *name); /* -1 if not a prelude name */

typedef struct {
  int is_upval;   /* 0 = source is a local slot of the enclosing frame,
                     1 = source is an upvalue of the enclosing closure */
  int index;
  char *name;
  void *bind;     /* sema-private Binding* (memoization) */
} Capture;

typedef struct FuncInfo {
  int n_slots;              /* frame slots needed (incl. params) */
  Capture *caps; int n_caps, cap_caps;
  unsigned char *param_captured; /* per param: boxed in a cell */
  int nparams;
  int arity;
} FuncInfo;

FuncInfo *funcinfo_new(Arena *a);

/* ---- module compilation driver hook ---------------------------------- */
/* Called when the analyzed module hits `use`. Given a module name (bare)
 * or path (from != NULL means the `use "path"` form, relative to the
 * importing file's directory), returns the fully analyzed ModuleInfo. */
typedef ModuleInfo *(*SemaUseHook)(void *ud, const char *name, const char *path,
                                   const char *from_dir, int line, int col);

typedef struct {
  Arena *a;
  DiagList *errs;
  SemaUseHook use_hook;
  void *use_ud;
} SemaEnv;

/* Analyze a parsed program as `mod`.
 *  - next_global: first free global slot (POR_N_PRELUDE normally;
 *    REPL passes its persistent count).
 * Fills mod->syms, mod->n_globals and all node annotations.
 * Returns 1 on success (0 = errors were reported). */
int sema_analyze(SemaEnv *env, Node *program, ModuleInfo *mod,
                 const char *from_dir, int next_global);

#endif
