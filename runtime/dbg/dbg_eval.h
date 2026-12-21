#ifndef POR_DBG_EVAL_H
#define POR_DBG_EVAL_H
/* POORIA debugger expression / statement evaluation.
 *
 * Watch expressions, the debug console, breakpoint conditions and log
 * messages are evaluated with the real compiler and the real VM:
 *
 *   1. The expression is parsed with the POORIA parser.
 *   2. A synthetic subroutine is compiled as a new proto in the module of
 *      the stopped frame, with the frame's visible locals and upvalues
 *      bound to synthetic parameters of the same type. Resolution of every
 *      other name (globals, functions, `use`d modules, types) is the
 *      program's own, with the program's own scoping and type checking.
 *   3. The subroutine is injected into the live Image (after verification,
 *      which keeps the program image untouched: the debugger never
 *      rewrites verified program code).
 *   4. The subroutine's closure is built with the stopped frame's own
 *      variable cells (snapshot) and called by the real VM on the frame's
 *      own stack, so reads of locals agree with the debugger's Locals view.
 *
 * Consequences: no expression language is invented, types are checked as
 * in the program, and evaluation cannot corrupt the verified program
 * image. Known limits (docs/LIMITATIONS.md): the paused frame's operand
 * stack temporaries are not visible; a variable is read as of the stop
 * (its value is passed into the evaluation), and only `set <variable> to
 * ...` as the single console statement is written back into the stopped
 * frame (through the debugger's own storage path, with type checking
 * performed against the variable's declared type). Mutations of heap
 * objects (`set p.x to ...`, `set xs[0] to ...`, `set m["k"] to ...`) act
 * on the shared object and persist.
 */

#include "dbg_session.h"

/* Evaluate `expr` in the context of VM frame `vm_frame`.
 *   allow_statements: debug console mode (declarations and statements
 *   allowed; the value of the last expression statement is returned).
 * Returns 0 and fills `out` (out->ok 1 on success, 0 with out->error on
 * a compile or runtime error). Returns -1 on internal failure. */
int dbg_eval_in_frame(DbgSession *s, int vm_frame, const char *expr,
                      int allow_statements, DbgEvalResult *out);

/* Boolean condition evaluation for breakpoints (returns 0 when the
 * condition evaluated to the Bool `true`). */
int dbg_eval_condition(DbgSession *s, int vm_frame, const char *expr,
                       DbgEvalResult *out);


#endif
