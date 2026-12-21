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

/* ---- debugger expression evaluation ---------------------------------- */
/* One variable visible to a watch expression: the name the debugger binds
 * in the synthetic evaluation function, its declared type text (as printed
 * by type_to_string, e.g. "Int", "List[Text]", "Point"; NULL means Any) and
 * the value the debugger will pass for it. */
typedef struct {
  const char *name;
  const char *type;    /* type text, NULL/"" = Any */
  int is_local;        /* 1: debugger passes it as a parameter; 0: global */
  int is_fix;          /* declared with 'fix' (assignment is rejected) */
  int slot;            /* global slot when is_local == 0 */
} DbgEvalVar;

/* Parse a type annotation text ("Int", "List[Text]", "Map[Text, Int]",
 * "Geometry.Point", "Box[Int]") into an unresolved Type node usable as a
 * declaration annotation. Returns NULL when the text is not a type. */
Type *sema_type_from_text(Arena *a, const char *text);

/* Analyze a parsed expression/statement list as the body of a synthetic
 * zero-argument debugger subroutine belonging to `mod`.
 *
 * The module's existing globals, functions, types and imports are in scope
 * exactly as in the module (from mod->syms, re-seeded as in a REPL round),
 * plus the variables in `vars[0..nvars)`:
 *   - is_local variables become parameters of the synthetic function
 *     (declared with their recorded type, so the program's own type rules
 *     apply to the expression);
 *   - global variables (module-level `let`/`fix` names that were already
 *     re-seeded from mod->syms) only need their visibility filtering done
 *     by the caller; passing them again with is_local == 0 is allowed and
 *     rebinds the existing global slot.
 * The result proto index is returned via *out_proto (codegen writes it),
 * and the synthetic function node via *out_fn. Returns 1 on success, 0 if
 * errors were reported (in env->errs). Globals created by declarations in
 * the snippet are NOT exported into `mod` (mod->n_syms/n_globals are
 * restored on return), so evaluation never changes the program's module. */
int sema_eval_snippet(SemaEnv *env, Node *program, ModuleInfo *mod,
                      const char *from_dir, const DbgEvalVar *vars, int nvars,
                      Node **out_fn);

#endif
