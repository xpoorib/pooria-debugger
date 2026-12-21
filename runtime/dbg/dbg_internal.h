#ifndef POR_DBG_INTERNAL_H
#define POR_DBG_INTERNAL_H
/* Internals shared between dbg_session.c and dbg_eval.c. Not part of the
 * public debugger API (dbg_session.h). */

#include "dbg_session.h"

/* One variable of the stopped frame, as seen by the evaluator. */
typedef struct {
  char *name;
  char *type; /* recorded type text ("Int", "List[Text]", "Point"); may be NULL */
  Value value;
  int is_global; /* lives in the module's global table */
  int slot;      /* global slot when is_global */
  int is_fix;
  int is_upval;
  int captured;
  int local_slot; /* frame-relative slot for non-global locals/params */
} EvalVar;

/* Collect the non-global variables visible in VM frame `vm_frame` (params,
 * upvalues and line-filtered locals). Returns the count and stores a
 * malloc'd array in *out (free with dbg_eval_free_vars). */
int dbg_eval_collect_vars(DbgSession *s, int vm_frame, EvalVar **out);
void dbg_eval_free_var(EvalVar *v);
void dbg_eval_free_vars(EvalVar *vars, int n);

/* Find the visible variable named `name` (locals/params, upvalues, then
 * module globals). Returns 1 when found. */
int dbg_eval_find_var(DbgSession *s, int vm_frame, const char *name,
                      EvalVar *out);

/* Store `v` into the live storage of the visible variable `name` of frame
 * vm_frame (local slot, cell, upvalue cell or module global). Returns 0 on
 * success, -1 if not visible/writable. */
int dbg_eval_store_var(DbgSession *s, int vm_frame, const char *name, Value v);

/* ModuleInfo for an image module index (NULL if unknown). */
ModuleInfo *dbg_session_module_info(DbgSession *s, int module_idx);

/* The session's scratch arena for evaluation ASTs (reset per evaluation). */
Arena *dbg_session_eval_arena(DbgSession *s);
CompileSession *dbg_session_cs(DbgSession *s);
/* Directory of the entry program (for relative `use` resolution). */
const char *dbg_session_program_dir(DbgSession *s);

/* Drop protos appended to the image by earlier evaluations (restores the
 * verified program image). Only safe when no evaluation is in progress. */
void dbg_session_drop_eval_protos(DbgSession *s);

/* Display text of a value for the debugger (Text is shown quoted). */
char *dbg_value_display(VM *vm, Value v);

#endif
