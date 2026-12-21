#include "dbg_hooks.h"
#include "vm.h"

/* ---- VM hooks ---------------------------------------------------------- */

void dbg_vm_tick(VM *vm) {
  const DbgHooks *h = vm->dbg;
  if (h && h->tick) h->tick(h->ud, vm);
}

void dbg_vm_unwind(VM *vm) {
  const DbgHooks *h = vm->dbg;
  if (h && h->unwind) h->unwind(h->ud, vm);
}

void dbg_vm_output(VM *vm, int is_err, const char *s, int len) {
  const DbgHooks *h = vm->dbg;
  if (h && h->output) {
    if (len > 0) h->output(h->ud, vm, is_err, s, len);
    return;
  }
  FILE *out = is_err ? stderr : vm->out;
  if (len > 0) fwrite(s, 1, (size_t)len, out);
  fflush(out);
}

/* ---- debugger GC roots ------------------------------------------------- */

void vm_dbg_root_push(VM *vm, Value v) {
  if (vm->n_dbg_roots == vm->cap_dbg_roots) {
    int nc = vm->cap_dbg_roots ? vm->cap_dbg_roots * 2 : 32;
    vm->dbg_roots = por_realloc(vm->dbg_roots, sizeof(Value) * (size_t)nc);
    vm->cap_dbg_roots = nc;
  }
  vm->dbg_roots[vm->n_dbg_roots++] = v;
}

void vm_dbg_roots_clear(VM *vm) { vm->n_dbg_roots = 0; }

/* ---- bytecode helpers -------------------------------------------------- */

int dbg_proto_line(const Proto *p, int ip) {
  int lo = 0, hi = p->nlines - 1, best = 0;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (p->line_off[mid] <= (uint32_t)ip) {
      best = p->line_val[mid];
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  return (int)best;
}

int dbg_insn_next(const Proto *p, int off) {
  if (off < 0 || off >= p->code_len) return -1;
  uint8_t op = p->code[off];
  if (op >= OP_COUNT) return -1;
  int sz;
  if (op == OP_MAKE_CLOSURE) {
    if (off + 4 > p->code_len) return -1;
    int nc = p->code[off + 3];
    sz = 4 + nc * 3;
  } else {
    int os = op_operand_size((OpCode)op);
    if (os < 0) return -1;
    sz = 1 + os;
  }
  if (off + sz > p->code_len) return -1;
  return off + sz;
}
