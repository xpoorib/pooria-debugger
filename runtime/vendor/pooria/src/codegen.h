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

#endif
