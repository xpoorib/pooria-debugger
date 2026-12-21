#ifndef POR_VM_H
#define POR_VM_H
/* POORIA virtual machine: stack machine with call frames, closures,
 * per-frame exception handlers and a custom error propagation system. */

#include "value.h"
#include "dbg_hooks.h"

#define VM_MAX_FRAMES 1024
#define VM_MAX_TRIES 128
#define VM_STACK_MAX (1u << 20)

typedef struct {
  int handler;      /* absolute ip of the rescue block */
  int stack_top;    /* operand stack height when the handler was installed */
} TryMark;

typedef struct {
  Proto *proto;
  Closure *cl;      /* closure being executed (NULL only before first call) */
  ModuleObj *mod;
  int ip;
  int base;         /* stack index of local slot 0 (first argument) */
  int ret_slot;     /* stack index of the callee slot (base - 1) */
  int ret_ip;       /* caller's ip after the call (for stack traces) */
  TryMark tries[VM_MAX_TRIES];
  int ntries;
} Frame;

struct VM {
  Image *im;
  Value *stack;
  int stack_cap, top;
  Frame *frames;
  int nframes, frames_cap;
  int start_depth;        /* frame count owned by the embedder (REPL) */

  Obj *objects;
  size_t bytes_alloc, next_gc;
  int gc_stress; /* POR_GC_STRESS: collect on every allocation */
  int no_trace;  /* suppress the uncaught-error stderr trace (por test) */
  /* temporary GC roots for native/VM code that holds a fresh object in a
   * C variable across another allocation (see gc.c mark_roots) */
  Value tmp_roots[8];
  int n_tmp_roots;

  int has_error;
  Value error_val;

  ModuleObj **mod_objs;
  int n_mods;

  FILE *in, *out;
  int exit_requested, exit_code;

  /* ---- debugger integration (NULL/false for a plain runtime) ---------- */
  const DbgHooks *dbg;      /* attached by the debugger; hooks are never
                               called when NULL (zero overhead path) */
  Value *dbg_roots;          /* GC roots owned by the debugger */
  int n_dbg_roots, cap_dbg_roots;
};

typedef struct {
  const char *name;
  NativeFn fn;
  int arity;        /* -1 = variadic */
} NativeEntry;

const NativeEntry *native_find(const char *name);
const NativeEntry *native_table(int *count);

VM *vm_create(Image *im, char **err);
void vm_destroy(VM *vm);

/* Run every module init proto in image order (a complete program).
 * Returns 0 on success; on uncaught error returns -1 and *err is set
 * to a malloc'd message (the VM has already printed the stack trace). */
int vm_run_program(VM *vm, char **err);

/* Run a single proto as a 0-argument call inside a module (REPL). */
int vm_run_snippet(VM *vm, int module_idx, int proto_idx, char **err);

/* Call any runtime value (closure or native) from embedder/debugger code.
 * The call runs with the interpreter's real semantics; the debugger hooks
 * still fire (the debugger suppresses stops during evaluation). On success
 * returns 0 and stores the result in *out; on a raised error returns -1 and
 * sets *err (malloc'd message) with vm->has_error cleared. */
int vm_call_value(VM *vm, Value callee, const Value *args, int argc,
                  Value *out, char **err);

/* Grow a module's global table (REPL adds globals across snippets). */
int vm_ensure_globals(VM *vm, int module_idx, int n_globals, char **err);

/* Stack access for natives that build containers incrementally
 * (a container must be on the stack while further objects are allocated,
 * so the collector can reach it). */
void vm_push(VM *vm, Value v);
Value vm_pop(VM *vm);

/* Error raising (used by the interpreter loop and natives). */
void vm_raise(VM *vm, Value err);
void vm_raise_msg(VM *vm, const char *kind, const char *fmt, ...);

/* Format any value canonically into a malloc'd string. */
char *vm_value_string(VM *vm, Value v);

/* Runtime type name of a value ("Int", "Text", record name, ...). */
const char *vm_type_name(VM *vm, Value v);

#endif
