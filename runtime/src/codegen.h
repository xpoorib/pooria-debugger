#ifndef POR_CODEGEN_H
#define POR_CODEGEN_H
/* AST -> POIR -> bytecode emission for one module. */

#include "ast.h"
#include "bc.h"
#include "ir.h"
#include "sema.h"

/* Emit the module top-level proto (and all nested function protos) into
 * `img`, registering a ModuleDef for `mod`.
 * Requires: sema has annotated `program`; mod->module_idx is assigned.
 * Returns 0 on success (errors appended to env->errs). */
int codegen_module(SemaEnv *env, Node *program, ModuleInfo *mod, Image *img);

/* Debugger evaluation support: emit a single annotated function node as a
 * proto in the image (no enclosing function). Returns the proto index or -1.
 * `fn` comes from sema_eval_snippet(); see dbg_eval.c. */
int cg_emit_eval_proto(SemaEnv *env, Node *fn, ModuleInfo *mod, Image *img);

#endif
