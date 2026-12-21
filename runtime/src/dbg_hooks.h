#ifndef POR_DBG_HOOKS_H
#define POR_DBG_HOOKS_H
/* POORIA debugger integration layer (see docs/RUNTIME_CHANGES.md).
 *
 * The runtime core calls these hooks at three points: before every
 * instruction fetch (tick), when an error starts propagating (unwind) and
 * when the program produces output (output).  A VM without hooks
 * (vm->dbg == NULL) behaves exactly like the uninstrumented upstream
 * runtime: every hook is a no-op in that case.
 *
 * The debugger itself lives in runtime/dbg/ (pordbg).  This header is the
 * only contract between the core and the debugger; the implementation of
 * the three VM hooks lives in dbg_hooks.c and is linked into every binary
 * built from these sources (`por` and `pordbg`).
 */

#include "value.h" /* Value, VM, Proto, Image */
#include "ast.h"   /* Arena, Node, ModuleInfo */

struct VM;
typedef struct DbgHooks DbgHooks;

struct DbgHooks {
  void *ud; /* debugger session (opaque) */
  /* Called at the top of the interpreter loop before the instruction at
   * f->ip is fetched.  The debugger may inspect the whole VM and may block
   * here (breakpoints, stepping, pause).  Must return to continue. */
  void (*tick)(void *ud, VM *vm);
  /* Called when vm->has_error is set and the interpreter is about to search
   * for a rescue handler.  Frames still hold the raising call chain.  May
   * block (exception breakpoints). */
  void (*unwind)(void *ud, VM *vm);
  /* Replaces direct writes to vm->out for program output (print, input
   * prompt).  is_err is reserved for runtime-produced diagnostics. */
  void (*output)(void *ud, VM *vm, int is_err, const char *s, int len);
};

/* ---- hooks called by the VM core (dbg_hooks.c) ------------------------ */
void dbg_vm_tick(VM *vm);
void dbg_vm_unwind(VM *vm);
void dbg_vm_output(VM *vm, int is_err, const char *s, int len);

/* Debugger-owned GC roots: values a paused debugger holds (variable handles,
 * evaluation temporaries) stay alive across collections. */
void vm_dbg_root_push(VM *vm, Value v);
void vm_dbg_roots_clear(VM *vm);

/* Line of the instruction at code offset `ip` (line-table binary search). */
int dbg_proto_line(const Proto *p, int ip);
/* Net effect of one instruction at `off`: offset of the next instruction. */
int dbg_insn_next(const Proto *p, int off);

/* ---- compile-time debug information collection ------------------------ */
/* Implemented by the debugger layer (runtime/dbg/dbg_info.c).  compile.c
 * calls dbg_info_collect() after codegen when a CompileSession has a
 * non-NULL dbg_info attached; the `por` CLI leaves it NULL. */
void dbg_info_collect(void *info, Arena *a, Node *program, ModuleInfo *mod,
                      Image *im, int init_proto, const char *file);

#endif
