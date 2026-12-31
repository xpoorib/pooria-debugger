#include "vm.h"
#include <math.h>

/* ================= stack helpers ====================================== */

static void push(VM *vm, Value v) {
  if (vm->top >= vm->stack_cap) {
    if ((unsigned)vm->stack_cap >= VM_STACK_MAX) {
      vm_raise_msg(vm, "fault", "operand stack overflow");
      return;
    }
    vm->stack_cap *= 2;
    if ((unsigned)vm->stack_cap > VM_STACK_MAX) vm->stack_cap = VM_STACK_MAX;
    vm->stack = por_realloc(vm->stack, sizeof(Value) * (size_t)vm->stack_cap);
  }
  vm->stack[vm->top++] = v;
}

static Value pop(VM *vm);
void vm_push(VM *vm, Value v) { push(vm, v); }
Value vm_pop(VM *vm) { return pop(vm); }

/* Temporary roots: VM/native code that builds an object in a C local and
 * then allocates again (e.g. message + kind strings before error_new)
 * must park it here — otherwise a collection in between frees it. */
static void root_push(VM *vm, Value v) {
  if (vm->n_tmp_roots < 8) vm->tmp_roots[vm->n_tmp_roots++] = v;
}
static void root_pop(VM *vm, int n) {
  vm->n_tmp_roots -= n;
  if (vm->n_tmp_roots < 0) vm->n_tmp_roots = 0;
}

static Value pop(VM *vm) {
  if (vm->top <= 0) {
    vm_raise_msg(vm, "fault", "internal: operand stack underflow");
    return val_nil();
  }
  return vm->stack[--vm->top];
}

static Value peek(VM *vm, int depth) {
  return vm->stack[vm->top - 1 - depth];
}

const char *vm_type_name(VM *vm, Value v) {
  switch (v.tag) {
    case VAL_NIL: return "Nil";
    case VAL_BOOL: return "Bool";
    case VAL_INT: return "Int";
    case VAL_NUM: return "Num";
    case VAL_OBJ:
      switch (v.o->kind) {
        case OBJ_STR: return "Text";
        case OBJ_LIST: return "List";
        case OBJ_MAP: return "Map";
        case OBJ_REC: return vm->im->records[((Rec *)v.o)->rec_idx].name;
        case OBJ_CLOSURE: return "Func";
        case OBJ_NATIVE: return "Func";
        case OBJ_CELL: return "Cell";
        case OBJ_MODULE: return "Module";
        case OBJ_ERROR: return "Error";
        case OBJ_ITER: return "Iterator";
      }
      return "Object";
  }
  return "?";
}

/* ================= errors ============================================== */

void vm_raise(VM *vm, Value err) {
  vm->has_error = 1;
  vm->error_val = err;
}

void vm_raise_msg(VM *vm, const char *kind, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)n + 1);
  vsnprintf(msg, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  /* operands of the failing operation are still on the stack (rooted);
   * the two fresh strings are parked in the temp roots because each
   * allocation may collect before the Error object exists */
  Str *m = str_new(vm, msg, n);
  root_push(vm, val_obj((Obj *)m));
  Str *k = str_new(vm, kind, (int)strlen(kind));
  root_push(vm, val_obj((Obj *)k));
  free(msg);
  ErrObj *e = error_new(vm, val_obj((Obj *)m), val_obj((Obj *)k));
  root_pop(vm, 2);
  vm_raise(vm, val_obj((Obj *)e));
}

char *vm_value_string(VM *vm, Value v) {
  Buf b;
  buf_init(&b);
  value_to_text(vm, v, &b);
  return buf_take(&b);
}

static const char *error_field_text(VM *vm, Value err, const char *field, Buf *scratch) {
  if (is_obj(err, OBJ_ERROR)) {
    ErrObj *e = (ErrObj *)err.o;
    Value v = strcmp(field, "message") == 0 ? e->message : e->kind;
    if (is_obj(v, OBJ_STR)) return ((Str *)v.o)->bytes;
    value_to_text(vm, v, scratch);
    return scratch->data ? scratch->data : "";
  }
  value_to_text(vm, err, scratch);
  return scratch->data ? scratch->data : "";
}

/* line of a code offset (binary search over the line table) */
static int proto_line(const Proto *p, int ip) {
  int lo = 0, hi = p->nlines - 1, best = 0;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (p->line_off[mid] <= (uint32_t)ip) { best = p->line_val[mid]; lo = mid + 1; }
    else hi = mid - 1;
  }
  return (int)best;
}

/* numeric pair: the Int -> Num widening means a statically-Num value may
 * still be tagged Int at runtime; arithmetic coerces in that case. */
static inline int numeric_pair(Value a, Value b) {
  return (a.tag == VAL_INT || a.tag == VAL_NUM) &&
         (b.tag == VAL_INT || b.tag == VAL_NUM);
}
static inline double to_f(Value v) { return v.tag == VAL_INT ? (double)v.i : v.n; }

static void print_trace(VM *vm, FILE *out) {
  Buf scratch;
  buf_init(&scratch);
  const char *kind = error_field_text(vm, vm->error_val, "kind", &scratch);
  const char *msg = error_field_text(vm, vm->error_val, "message", &scratch);
  fprintf(out, "pooria: uncaught error (%s): %s\n", kind, msg);
  for (int fi = vm->nframes - 1; fi >= vm->start_depth; fi--) {
    Frame *fr = &vm->frames[fi];
    int ip = (fi == vm->nframes - 1) ? fr->ip - 1 : fr->ret_ip;
    if (ip < 0) ip = 0;
    fprintf(out, "  at %s (line %d)\n",
            fr->proto->name ? fr->proto->name : "?", proto_line(fr->proto, ip));
  }
  buf_free(&scratch);
}

/* ================= calls =============================================== */

static void setup_frame(VM *vm, int callee_idx, Closure *cl) {
  Proto *proto = &vm->im->protos[cl->proto_idx];
  /* bound the local-slot reservation: a verified image may request up to
   * 65535 locals per frame; nested frames must not grow the stack past
   * VM_STACK_MAX (memory-exhaustion guard for crafted bytecode) */
  int need = callee_idx + 1 + proto->max_locals;
  if (need > (int)VM_STACK_MAX) {
    vm->top = callee_idx; /* drop the callee/args */
    vm_raise_msg(vm, "fault",
                 "frame for '%s' needs %d stack slots (limit %d)",
                 proto->name ? proto->name : "?", need, VM_STACK_MAX);
    return;
  }
  if (vm->nframes >= VM_MAX_FRAMES) {
    vm->top = callee_idx; /* drop the callee/args */
    vm_raise_msg(vm, "fault", "call stack overflow (limit %d)", VM_MAX_FRAMES);
    return;
  }
  if (vm->nframes == vm->frames_cap) {
    vm->frames_cap *= 2;
    vm->frames = por_realloc(vm->frames, sizeof(Frame) * (size_t)vm->frames_cap);
  }
  Frame *f = &vm->frames[vm->nframes++];
  f->proto = proto;
  f->cl = cl;
  f->mod = cl->mod;
  f->ip = 0;
  f->base = callee_idx + 1;
  f->ret_slot = callee_idx;
  f->ret_ip = 0;
  f->ntries = 0;
  /* reserve the local-slot region so expression temporaries never collide
   * with locals; zero it (nil) for GC safety */
  if (need > vm->stack_cap) {
    while (vm->stack_cap < need) vm->stack_cap *= 2;
    if ((unsigned)vm->stack_cap > VM_STACK_MAX) vm->stack_cap = VM_STACK_MAX;
    vm->stack = por_realloc(vm->stack, sizeof(Value) * (size_t)vm->stack_cap);
  }
  for (int i = vm->top; i < need; i++) vm->stack[i] = val_nil();
  vm->top = need;
}

/* ================= instruction fetch =================================== */

static uint8_t rd_u8(VM *vm) {
  Frame *f = &vm->frames[vm->nframes - 1];
  if (f->ip >= f->proto->code_len) {
    vm_raise_msg(vm, "fault", "internal: instruction pointer out of range");
    return 0;
  }
  return f->proto->code[f->ip++];
}
static uint16_t rd_u16(VM *vm) {
  uint8_t a = rd_u8(vm);
  uint8_t b = rd_u8(vm);
  return (uint16_t)(a | (b << 8));
}
static int32_t rd_i32(VM *vm) {
  uint32_t a = rd_u8(vm), b = rd_u8(vm), c = rd_u8(vm), d = rd_u8(vm);
  return (int32_t)(a | (b << 8) | (c << 16) | (d << 24));
}

/* ================= the interpreter loop ================================ */

/* Run until the frame count returns to start_depth.
 * Returns 0 normally, -1 on an uncaught error (trace already printed). */
static int run(VM *vm) {
  for (;;) {
    if (vm->has_error) goto unwind;
    if (vm->exit_requested) { vm->nframes = vm->start_depth; return 0; }
    if (vm->nframes <= vm->start_depth) return 0;

    Frame *f = &vm->frames[vm->nframes - 1];
    Proto *pr = f->proto;
    if (f->ip < 0 || f->ip >= pr->code_len) {
      vm_raise_msg(vm, "fault", "internal: instruction pointer out of range");
      continue;
    }
    uint8_t op;
    dbg_vm_tick(vm); /* debugger: may pause / break before this instruction */
    if (vm->has_error) goto unwind; /* the hook may have raised */
    /* re-fetch: the debugger may have grown the image (evaluation protos) */
    f = &vm->frames[vm->nframes - 1];
    pr = f->proto;
    if (f->ip < 0 || f->ip >= pr->code_len) continue;
    op = pr->code[f->ip++];

    switch ((OpCode)op) {
      case OP_NOP: break;
      case OP_PUSH_NIL: push(vm, val_nil()); break;
      case OP_PUSH_TRUE: push(vm, val_bool(1)); break;
      case OP_PUSH_FALSE: push(vm, val_bool(0)); break;
      case OP_PUSH_INT: push(vm, val_int(vm->im->consts[rd_u16(vm)].i)); break;
      case OP_PUSH_FLOAT: push(vm, val_num(vm->im->consts[rd_u16(vm)].n)); break;
      case OP_PUSH_STR: {
        Const *c = &vm->im->consts[rd_u16(vm)];
        push(vm, val_obj(str_new(vm, c->s, c->slen)));
        break;
      }
      case OP_POP: pop(vm); break;
      case OP_DUP: push(vm, peek(vm, 0)); break;

      case OP_LOAD_LOCAL: {
        uint16_t s = rd_u16(vm);
        push(vm, vm->stack[f->base + s]);
        break;
      }
      case OP_STORE_LOCAL: {
        uint16_t s = rd_u16(vm);
        vm->stack[f->base + s] = pop(vm);
        break;
      }
      case OP_LOAD_CELL: {
        uint16_t s = rd_u16(vm);
        Value c = vm->stack[f->base + s];
        if (!is_obj(c, OBJ_CELL)) {
          vm_raise_msg(vm, "fault", "internal: local %u is not a cell", s);
          break;
        }
        push(vm, ((Cell *)c.o)->v);
        break;
      }
      case OP_STORE_CELL: {
        uint16_t s = rd_u16(vm);
        Value c = vm->stack[f->base + s];
        if (!is_obj(c, OBJ_CELL)) {
          vm_raise_msg(vm, "fault", "internal: local %u is not a cell", s);
          pop(vm);
          break;
        }
        ((Cell *)c.o)->v = pop(vm);
        break;
      }
      case OP_LOAD_UPVAL: {
        uint16_t s = rd_u16(vm);
        Value c = f->cl->cells[s];
        if (!is_obj(c, OBJ_CELL)) {
          vm_raise_msg(vm, "fault", "internal: upvalue %u is not a cell", s);
          break;
        }
        push(vm, ((Cell *)c.o)->v);
        break;
      }
      case OP_STORE_UPVAL: {
        uint16_t s = rd_u16(vm);
        Value c = f->cl->cells[s];
        if (!is_obj(c, OBJ_CELL)) {
          vm_raise_msg(vm, "fault", "internal: upvalue %u is not a cell", s);
          pop(vm);
          break;
        }
        ((Cell *)c.o)->v = pop(vm);
        break;
      }
      case OP_LOAD_GLOBAL: {
        uint16_t s = rd_u16(vm);
        if (s >= f->mod->globals_cap) {
          vm_raise_msg(vm, "fault", "internal: global slot %u out of range", s);
          break;
        }
        push(vm, f->mod->globals[s]);
        break;
      }
      case OP_STORE_GLOBAL: {
        uint16_t s = rd_u16(vm);
        if (s >= f->mod->globals_cap) {
          vm_raise_msg(vm, "fault", "internal: global slot %u out of range", s);
          pop(vm);
          break;
        }
        f->mod->globals[s] = pop(vm);
        break;
      }
      case OP_PUSH_MODULE: {
        uint16_t s = rd_u16(vm);
        if (s >= vm->n_mods) {
          vm_raise_msg(vm, "fault", "internal: module %u out of range", s);
          break;
        }
        push(vm, val_obj((Obj *)vm->mod_objs[s]));
        break;
      }
      case OP_PUSH_NATIVE: {
        Const *c = &vm->im->consts[rd_u16(vm)];
        const NativeEntry *ne = native_find(c->s);
        if (!ne) {
          vm_raise_msg(vm, "fault", "native '%s' is not provided by this runtime", c->s);
          break;
        }
        Native *n = (Native *)gc_alloc(vm, sizeof(Native), OBJ_NATIVE);
        n->name = ne->name;
        n->fn = ne->fn;
        n->arity = ne->arity;
        push(vm, val_obj((Obj *)n));
        break;
      }

      /* ---- arithmetic ---- */
      case OP_ADD: {
        Value b = pop(vm), a = pop(vm);
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          int64_t r;
          if (__builtin_add_overflow(a.i, b.i, &r)) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "integer overflow in +");
            break;
          }
          push(vm, val_int(r));
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          push(vm, val_num(a.n + b.n));
        } else if (is_obj(a, OBJ_STR) && is_obj(b, OBJ_STR)) {
          /* both operands remain reachable below: re-push for GC safety */
          push(vm, a); push(vm, b);
          Str *r = str_concat(vm, (Str *)a.o, (Str *)b.o);
          if (!r) break; /* fault raised; a and b stay on the stack */
          vm->top -= 2;
          push(vm, val_obj((Obj *)r));
        } else if (numeric_pair(a, b)) {
          push(vm, val_num(to_f(a) + to_f(b)));
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot add %s and %s",
                       vm_type_name(vm, a), vm_type_name(vm, b));
        }
        break;
      }
      case OP_SUB: {
        Value b = pop(vm), a = pop(vm);
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          int64_t r;
          if (__builtin_sub_overflow(a.i, b.i, &r)) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "integer overflow in -");
            break;
          }
          push(vm, val_int(r));
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          push(vm, val_num(a.n - b.n));
        } else if (numeric_pair(a, b)) {
          push(vm, val_num(to_f(a) - to_f(b)));
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot subtract %s from %s",
                       vm_type_name(vm, b), vm_type_name(vm, a));
        }
        break;
      }
      case OP_MUL: {
        Value b = pop(vm), a = pop(vm);
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          int64_t r;
          if (__builtin_mul_overflow(a.i, b.i, &r)) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "integer overflow in *");
            break;
          }
          push(vm, val_int(r));
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          push(vm, val_num(a.n * b.n));
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot multiply %s and %s",
                       vm_type_name(vm, a), vm_type_name(vm, b));
        }
        break;
      }
      case OP_DIV: {
        Value b = pop(vm), a = pop(vm);
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          if (b.i == 0) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "division by zero");
            break;
          }
          if (a.i == INT64_MIN && b.i == -1) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "integer overflow in /");
            break;
          }
          push(vm, val_int(a.i / b.i));
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          push(vm, val_num(a.n / b.n));
        } else if (numeric_pair(a, b)) {
          push(vm, val_num(to_f(a) / to_f(b)));
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot divide these operands");
        }
        break;
      }
      case OP_MOD: {
        Value b = pop(vm), a = pop(vm);
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          if (b.i == 0) {
            push(vm, a); push(vm, b);
            vm_raise_msg(vm, "fault", "modulo by zero");
            break;
          }
          int64_t r = (a.i == INT64_MIN && b.i == -1) ? 0 : a.i % b.i;
          push(vm, val_int(r));
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          push(vm, val_num(fmod(a.n, b.n)));
        } else if (numeric_pair(a, b)) {
          push(vm, val_num(fmod(to_f(a), to_f(b))));
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot compute remainder of these operands");
        }
        break;
      }
      case OP_NEG: {
        Value a = pop(vm);
        if (a.tag == VAL_INT) {
          if (a.i == INT64_MIN) { push(vm, a); vm_raise_msg(vm, "fault", "integer overflow in unary -"); break; }
          push(vm, val_int(-a.i));
        } else if (a.tag == VAL_NUM) {
          push(vm, val_num(-a.n));
        } else {
          push(vm, a);
          vm_raise_msg(vm, "fault", "cannot negate %s", vm_type_name(vm, a));
        }
        break;
      }

      /* ---- comparison ---- */
      case OP_EQ: {
        Value b = pop(vm), a = pop(vm);
        int eq = (numeric_pair(a, b) && a.tag != b.tag)
                     ? to_f(a) == to_f(b)
                     : value_eq(a, b);
        push(vm, val_bool(eq));
        break;
      }
      case OP_NE: {
        Value b = pop(vm), a = pop(vm);
        int eq = (numeric_pair(a, b) && a.tag != b.tag)
                     ? to_f(a) == to_f(b)
                     : value_eq(a, b);
        push(vm, val_bool(!eq));
        break;
      }
      case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
        Value b = pop(vm), a = pop(vm);
        int cmp = 0, ok = 1;
        if (a.tag == VAL_INT && b.tag == VAL_INT) {
          cmp = a.i < b.i ? -1 : a.i > b.i ? 1 : 0;
        } else if (a.tag == VAL_NUM && b.tag == VAL_NUM) {
          cmp = a.n < b.n ? -1 : a.n > b.n ? 1 : 0;
        } else if (numeric_pair(a, b)) {
          double x = to_f(a), y = to_f(b);
          cmp = x < y ? -1 : x > y ? 1 : 0;
        } else if (is_obj(a, OBJ_STR) && is_obj(b, OBJ_STR)) {
          Str *x = (Str *)a.o, *y = (Str *)b.o;
          int n = x->len < y->len ? x->len : y->len;
          int c = memcmp(x->bytes, y->bytes, (size_t)n);
          cmp = c != 0 ? c : (x->len < y->len ? -1 : x->len > y->len ? 1 : 0);
        } else {
          push(vm, a); push(vm, b);
          vm_raise_msg(vm, "fault", "cannot order %s and %s",
                       vm_type_name(vm, a), vm_type_name(vm, b));
          ok = 0;
        }
        if (!ok) break;
        int r = 0;
        switch ((OpCode)op) {
          case OP_LT: r = cmp < 0; break;
          case OP_LE: r = cmp <= 0; break;
          case OP_GT: r = cmp > 0; break;
          default: r = cmp >= 0; break;
        }
        push(vm, val_bool(r));
        break;
      }
      case OP_TONUM: {
        Value v = peek(vm, 0);
        if (v.tag == VAL_INT) vm->stack[vm->top - 1] = val_num((double)v.i);
        else if (v.tag != VAL_NUM) {
          vm_raise_msg(vm, "fault", "cannot convert %s to Num",
                       vm_type_name(vm, v));
        }
        break;
      }
      case OP_NOT: {
        Value a = pop(vm);
        if (a.tag != VAL_BOOL) {
          push(vm, a);
          vm_raise_msg(vm, "fault", "'not' applied to %s (expected Bool)", vm_type_name(vm, a));
          break;
        }
        push(vm, val_bool(!a.b));
        break;
      }

      /* ---- control flow ---- */
      case OP_JMP: {
        int32_t rel = rd_i32(vm);
        f->ip += rel;
        break;
      }
      case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
        int32_t rel = rd_i32(vm);
        Value c = pop(vm);
        if (c.tag != VAL_BOOL) {
          push(vm, c);
          vm_raise_msg(vm, "fault", "condition is %s (expected Bool)", vm_type_name(vm, c));
          break;
        }
        int take = (op == OP_JMP_IF_FALSE) ? !c.b : c.b;
        if (take) f->ip += rel;
        break;
      }
      case OP_CALL: {
        uint8_t argc = rd_u8(vm);
        if (vm->top < argc + 1) {
          vm_raise_msg(vm, "fault", "internal: call with %d arguments but no callee", argc);
          break;
        }
        int callee_idx = vm->top - argc - 1;
        Value callee = vm->stack[callee_idx];
        if (is_obj(callee, OBJ_NATIVE)) {
          Native *nat = (Native *)callee.o;
          if (nat->arity >= 0 && nat->arity != argc) {
            vm_raise_msg(vm, "fault", "native '%s' expects %d argument%s but got %d",
                         nat->name, nat->arity, nat->arity == 1 ? "" : "s", argc);
            break;
          }
          Value res = nat->fn(vm, &vm->stack[callee_idx + 1], argc);
          if (vm->has_error) break;
          vm->top = callee_idx;
          push(vm, res);
          break;
        }
        if (is_obj(callee, OBJ_CLOSURE)) {
          Closure *cl = (Closure *)callee.o;
          Proto *proto = &vm->im->protos[cl->proto_idx];
          if (proto->arity != argc) {
            vm_raise_msg(vm, "fault", "'%s' expects %d argument%s but got %d",
                         cl->proto_name ? cl->proto_name : "function",
                         proto->arity, proto->arity == 1 ? "" : "s", argc);
            break;
          }
          f->ret_ip = f->ip; /* call site for stack traces */
          setup_frame(vm, callee_idx, cl);
          if (vm->has_error) break;
          continue; /* refetch frame */
        }
        vm_raise_msg(vm, "fault", "value of type %s is not callable", vm_type_name(vm, callee));
        break;
      }
      case OP_RET: {
        Value ret = pop(vm);
        vm->top = f->ret_slot;
        vm->nframes--;
        push(vm, ret);
        if (vm->nframes <= vm->start_depth) return 0;
        break;
      }

      /* ---- closures & cells ---- */
      case OP_MAKE_CLOSURE: {
        uint16_t pidx = rd_u16(vm);
        uint8_t nc = rd_u8(vm);
        if (pidx >= vm->im->n_protos) {
          vm_raise_msg(vm, "fault", "internal: bad proto index in make_closure");
          break;
        }
        if (nc != vm->im->protos[pidx].n_upvals) {
          /* otherwise cells[] would be indexed past its end */
          vm_raise_msg(vm, "fault", "internal: closure capture count mismatch");
          break;
        }
        Closure *cl = closure_new(vm, pidx, f->mod, nc);
        push(vm, val_obj((Obj *)cl)); /* root before filling cells */
        for (int k = 0; k < nc; k++) {
          uint8_t src = rd_u8(vm);
          uint16_t idx = rd_u16(vm);
          if (src == 0) {
            if (f->base + idx >= vm->top) {
              vm_raise_msg(vm, "fault", "internal: capture slot out of range");
              break;
            }
            Value cell = vm->stack[f->base + idx];
            if (!is_obj(cell, OBJ_CELL)) {
              vm_raise_msg(vm, "fault", "internal: captured local is not boxed");
              break;
            }
            cl->cells[k] = cell;
          } else {
            cl->cells[k] = f->cl->cells[idx];
          }
        }
        break;
      }
      case OP_BOX: {
        Value v = peek(vm, 0);
        Cell *c = cell_new(vm, v);
        vm->stack[vm->top - 1] = val_obj((Obj *)c);
        break;
      }

      /* ---- collections ---- */
      case OP_NEW_LIST: {
        uint16_t n = rd_u16(vm);
        if (vm->top < n) { vm_raise_msg(vm, "fault", "internal: list build underflow"); break; }
        List *l = list_new(vm, n);
        for (int i = 0; i < n; i++) l->items[i] = vm->stack[vm->top - n + i];
        l->len = n;
        vm->top -= n;
        push(vm, val_obj((Obj *)l));
        break;
      }
      case OP_NEW_MAP: {
        uint16_t n = rd_u16(vm);
        if (vm->top < 2 * n) { vm_raise_msg(vm, "fault", "internal: map build underflow"); break; }
        Map *m = map_new(vm, n);
        for (int i = 0; i < n; i++) {
          map_set(vm, m, vm->stack[vm->top - 2 * n + 2 * i],
                  vm->stack[vm->top - 2 * n + 2 * i + 1]);
          if (vm->has_error) break;
        }
        if (vm->has_error) break;
        vm->top -= 2 * n;
        push(vm, val_obj((Obj *)m));
        break;
      }
      case OP_NEW_RECORD: {
        uint16_t idx = rd_u16(vm);
        int nf = vm->im->records[idx].nfields;
        if (vm->top < nf) { vm_raise_msg(vm, "fault", "internal: record build underflow"); break; }
        Rec *r = rec_new(vm, idx);
        for (int i = 0; i < nf; i++) r->fields[i] = vm->stack[vm->top - nf + i];
        vm->top -= nf;
        push(vm, val_obj((Obj *)r));
        break;
      }
      case OP_INDEX_GET: {
        Value idx = pop(vm), obj = pop(vm);
        if (is_obj(obj, OBJ_LIST)) {
          List *l = (List *)obj.o;
          if (idx.tag != VAL_INT) {
            push(vm, obj); push(vm, idx);
            vm_raise_msg(vm, "fault", "list index must be Int");
            break;
          }
          if (idx.i < 0 || idx.i >= l->len) {
            push(vm, obj); push(vm, idx);
            vm_raise_msg(vm, "fault", "index %lld out of bounds (length %d)",
                         (long long)idx.i, l->len);
            break;
          }
          push(vm, l->items[idx.i]);
        } else if (is_obj(obj, OBJ_MAP)) {
          Value out;
          if (map_get((Map *)obj.o, idx, &out)) {
            push(vm, out);
          } else {
            char *k = vm_value_string(vm, idx);
            push(vm, obj); push(vm, idx);
            vm_raise_msg(vm, "fault", "key %s not found in map", k);
            free(k);
          }
        } else if (is_obj(obj, OBJ_STR)) {
          Str *s = (Str *)obj.o;
          if (idx.tag != VAL_INT) {
            push(vm, obj); push(vm, idx);
            vm_raise_msg(vm, "fault", "text index must be Int");
            break;
          }
          int count = str_char_count(s);
          if (idx.i < 0 || idx.i >= count) {
            push(vm, obj); push(vm, idx);
            vm_raise_msg(vm, "fault", "text index %lld out of bounds (length %d)",
                         (long long)idx.i, count);
            break;
          }
          int boff = str_byte_index(s, (int)idx.i);
          int clen = 0;
          str_char_at(s, boff, &clen);
          push(vm, val_obj((Obj *)str_new(vm, s->bytes + boff, clen)));
        } else {
          push(vm, obj); push(vm, idx);
          vm_raise_msg(vm, "fault", "value of type %s cannot be indexed", vm_type_name(vm, obj));
        }
        break;
      }
      case OP_INDEX_SET: {
        Value v = pop(vm), idx = pop(vm), obj = pop(vm);
        if (is_obj(obj, OBJ_LIST)) {
          List *l = (List *)obj.o;
          if (idx.tag != VAL_INT) {
            push(vm, obj); push(vm, idx); push(vm, v);
            vm_raise_msg(vm, "fault", "list index must be Int");
            break;
          }
          if (idx.i < 0 || idx.i >= l->len) {
            push(vm, obj); push(vm, idx); push(vm, v);
            vm_raise_msg(vm, "fault", "index %lld out of bounds (length %d)",
                         (long long)idx.i, l->len);
            break;
          }
          l->items[idx.i] = v;
        } else if (is_obj(obj, OBJ_MAP)) {
          map_set(vm, (Map *)obj.o, idx, v);
          if (vm->has_error) { push(vm, obj); push(vm, idx); push(vm, v); }
        } else {
          push(vm, obj); push(vm, idx); push(vm, v);
          vm_raise_msg(vm, "fault", "value of type %s cannot be indexed", vm_type_name(vm, obj));
        }
        break;
      }
      case OP_FIELD_GET: {
        Const *namec = &vm->im->consts[rd_u16(vm)];
        Value obj = pop(vm);
        if (is_obj(obj, OBJ_REC)) {
          Rec *r = (Rec *)obj.o;
          RecordDef *def = &vm->im->records[r->rec_idx];
          for (int i = 0; i < def->nfields; i++)
            if (def->field_len[i] == namec->slen &&
                memcmp(def->field_names[i], namec->s, (size_t)namec->slen) == 0) {
              push(vm, r->fields[i]);
              goto field_get_done;
            }
          push(vm, obj);
          vm_raise_msg(vm, "fault", "record has no field '%s'", namec->s);
        } else if (is_obj(obj, OBJ_MODULE)) {
          ModuleObj *m = (ModuleObj *)obj.o;
          const ModuleDef *md = &vm->im->modules[m->idx];
          for (int i = 0; i < md->n_globals; i++)
            if (strcmp(md->global_names[i], namec->s) == 0) {
              push(vm, m->globals[POR_N_PRELUDE + i]);
              goto field_get_done;
            }
          push(vm, obj);
          vm_raise_msg(vm, "fault", "module '%s' has no member '%s'", m->name->bytes, namec->s);
        } else if (is_obj(obj, OBJ_ERROR)) {
          ErrObj *e = (ErrObj *)obj.o;
          if (strcmp(namec->s, "message") == 0) push(vm, e->message);
          else if (strcmp(namec->s, "kind") == 0) push(vm, e->kind);
          else {
            push(vm, obj);
            vm_raise_msg(vm, "fault", "Error has no field '%s'", namec->s);
          }
        } else {
          push(vm, obj);
          vm_raise_msg(vm, "fault", "value of type %s has no fields", vm_type_name(vm, obj));
        }
      field_get_done:
        break;
      }
      case OP_FIELD_SET: {
        Const *namec = &vm->im->consts[rd_u16(vm)];
        Value v = pop(vm), obj = pop(vm);
        if (is_obj(obj, OBJ_REC)) {
          Rec *r = (Rec *)obj.o;
          RecordDef *def = &vm->im->records[r->rec_idx];
          for (int i = 0; i < def->nfields; i++)
            if (def->field_len[i] == namec->slen &&
                memcmp(def->field_names[i], namec->s, (size_t)namec->slen) == 0) {
              r->fields[i] = v;
              goto field_set_done;
            }
          push(vm, obj); push(vm, v);
          vm_raise_msg(vm, "fault", "record has no field '%s'", namec->s);
        } else {
          push(vm, obj); push(vm, v);
          vm_raise_msg(vm, "fault", "value of type %s has no fields", vm_type_name(vm, obj));
        }
      field_set_done:
        break;
      }

      /* ---- iteration ---- */
      case OP_ITER_NEW: {
        Value t = peek(vm, 0);
        IterKind ik;
        if (is_obj(t, OBJ_LIST)) ik = ITER_LIST;
        else if (is_obj(t, OBJ_MAP)) ik = ITER_MAP;
        else if (is_obj(t, OBJ_STR)) ik = ITER_TEXT;
        else {
          vm_raise_msg(vm, "fault", "value of type %s is not iterable", vm_type_name(vm, t));
          break;
        }
        Iter *it = (Iter *)gc_alloc(vm, sizeof(Iter), OBJ_ITER);
        it->ikind = ik;
        it->target = t;
        it->pos = 0;
        vm->stack[vm->top - 1] = val_obj((Obj *)it);
        break;
      }
      case OP_ITER_NEXT: {
        int32_t rel = rd_i32(vm);
        if (vm->top < 1 || !is_obj(peek(vm, 0), OBJ_ITER)) {
          vm_raise_msg(vm, "fault", "internal: iterator missing");
          break;
        }
        Iter *it = (Iter *)peek(vm, 0).o;
        if (it->ikind == ITER_LIST) {
          List *l = (List *)it->target.o;
          if (it->pos < l->len) { push(vm, l->items[it->pos++]); break; }
          pop(vm); f->ip += rel;
        } else if (it->ikind == ITER_TEXT) {
          Str *s = (Str *)it->target.o;
          if (it->pos < s->len) {
            int clen = 0;
            str_char_at(s, (int)it->pos, &clen);
            Str *ch = str_new(vm, s->bytes + it->pos, clen);
            it->pos += clen;
            push(vm, val_obj((Obj *)ch));
            break;
          }
          pop(vm); f->ip += rel;
        } else {
          Map *m = (Map *)it->target.o;
          int64_t i = it->pos;
          while (i < m->cap && m->state[i] != 1) i++;
          if (i < m->cap) {
            it->pos = i + 1;
            push(vm, m->keys[i]);
            break;
          }
          pop(vm); f->ip += rel;
        }
        break;
      }

      /* ---- errors ---- */
      case OP_PUSH_TRY: {
        int32_t rel = rd_i32(vm);
        if (f->ntries >= VM_MAX_TRIES) {
          vm_raise_msg(vm, "fault", "too many nested attempt blocks");
          break;
        }
        f->tries[f->ntries].handler = f->ip + rel;
        f->tries[f->ntries].stack_top = vm->top;
        f->ntries++;
        break;
      }
      case OP_POP_TRY:
        if (f->ntries > 0) f->ntries--;
        else vm_raise_msg(vm, "fault", "internal: no active handler to pop");
        break;
      case OP_RAISE: {
        Value v = peek(vm, 0);
        Value err;
        if (is_obj(v, OBJ_ERROR)) {
          err = v;
        } else if (is_obj(v, OBJ_STR)) {
          Str *k = str_new(vm, "error", 5);
          root_push(vm, val_obj((Obj *)k));
          err = val_obj(error_new(vm, v, val_obj((Obj *)k)));
          root_pop(vm, 1);
        } else {
          Buf b; buf_init(&b);
          value_to_text(vm, v, &b);
          Str *m = str_new(vm, b.data ? b.data : "?", (int)b.len);
          root_push(vm, val_obj((Obj *)m));
          Str *k = str_new(vm, "error", 5);
          root_push(vm, val_obj((Obj *)k));
          buf_free(&b);
          err = val_obj(error_new(vm, val_obj((Obj *)m), val_obj((Obj *)k)));
          root_pop(vm, 2);
        }
        vm_raise(vm, err);
        break;
      }

      default:
        vm_raise_msg(vm, "fault", "internal: unknown opcode 0x%02x", op);
        break;
    }
    continue;

  unwind:
    /* find the nearest active handler */
    {
      dbg_vm_unwind(vm); /* debugger: exception breakpoint (frames intact) */
      if (!vm->has_error) continue; /* hook handled/cleared the error */
      int handled = 0;
      for (int fi = vm->nframes - 1; fi >= vm->start_depth; fi--) {
        Frame *fr = &vm->frames[fi];
        if (fr->ntries > 0) {
          TryMark m = fr->tries[--fr->ntries];
          vm->nframes = fi + 1;
          vm->top = m.stack_top;
          push(vm, vm->error_val);
          fr->ip = m.handler;
          vm->has_error = 0;
          handled = 1;
          break;
        }
      }
      if (!handled) {
        if (!vm->no_trace) print_trace(vm, stderr);
        return -1;
      }
    }
  }
}

/* ================= construction ======================================== */

/* Fill the POR_N_PRELUDE prelude slots of a module with native values. */
static int fill_prelude(VM *vm, ModuleObj *m) {
  static const char *names[8] = {
    "print", "input", "len", "type_of", "to_text", "to_int", "to_num",
    "assert"
  };
  for (int i = 0; i < POR_N_PRELUDE; i++) {
    const NativeEntry *ne = native_find(names[i]);
    if (!ne) return -1;
    Native *n = (Native *)gc_alloc(vm, sizeof(Native), OBJ_NATIVE);
    n->name = ne->name;
    n->fn = ne->fn;
    n->arity = ne->arity;
    m->globals[i] = val_obj((Obj *)n);
  }
  return 0;
}

VM *vm_create(Image *im, char **err) {
  *err = NULL;
  VM *vm = por_calloc(1, sizeof(VM));
  vm->im = im;
  vm->stack_cap = 4096;
  vm->stack = por_calloc((size_t)vm->stack_cap, sizeof(Value));
  vm->frames_cap = 64;
  vm->frames = por_calloc((size_t)vm->frames_cap, sizeof(Frame));
  vm->in = stdin;
  vm->out = stdout;
  vm->next_gc = 1024 * 1024;
  vm->gc_stress = getenv("POR_GC_STRESS") != NULL;

  vm->n_mods = im->n_modules;
  vm->mod_objs = por_calloc((size_t)(im->n_modules ? im->n_modules : 1), sizeof(ModuleObj *));
  for (int i = 0; i < im->n_modules; i++) {
    const ModuleDef *md = &im->modules[i];
    ModuleObj *m = (ModuleObj *)gc_alloc(vm, sizeof(ModuleObj), OBJ_MODULE);
    /* m is not reachable from any root until mod_objs[i] is set; park it
     * while its name string and prelude natives allocate */
    root_push(vm, val_obj((Obj *)m));
    m->idx = i;
    m->globals_cap = POR_N_PRELUDE + md->n_globals;
    if (m->globals_cap < POR_N_PRELUDE) m->globals_cap = POR_N_PRELUDE;
    m->globals = por_calloc((size_t)m->globals_cap, sizeof(Value));
    m->name = str_new(vm, md->name, (int)strlen(md->name));
    if (fill_prelude(vm, m) != 0) {
      *err = por_strdup("internal: prelude native missing from registry");
      root_pop(vm, 1);
      vm_destroy(vm);
      return NULL;
    }
    vm->mod_objs[i] = m;
    root_pop(vm, 1);
  }
  return vm;
}

void vm_destroy(VM *vm) {
  if (!vm) return;
  Obj *o = vm->objects;
  while (o) {
    Obj *n = o->next;
    switch (o->kind) {
      case OBJ_LIST: free(((List *)o)->items); break;
      case OBJ_MAP: {
        Map *m = (Map *)o;
        free(m->keys); free(m->vals); free(m->state);
        break;
      }
      case OBJ_REC: free(((Rec *)o)->fields); break;
      case OBJ_CLOSURE: free(((Closure *)o)->cells); break;
      case OBJ_MODULE: free(((ModuleObj *)o)->globals); break;
      default: break;
    }
    free(o);
    o = n;
  }
  free(vm->stack);
  free(vm->frames);
  free(vm->mod_objs);
  free(vm->dbg_roots);
  free(vm);
}

/* Grow a module's global table (REPL adds globals across snippets). */
int vm_ensure_globals(VM *vm, int module_idx, int n_globals, char **err) {
  if (err) *err = NULL;
  if (module_idx < 0 || module_idx >= vm->n_mods) return -1;
  ModuleObj *m = vm->mod_objs[module_idx];
  int need = POR_N_PRELUDE + n_globals;
  if (need <= m->globals_cap) return 0;
  int cap = m->globals_cap ? m->globals_cap : POR_N_PRELUDE;
  while (cap < need) cap *= 2;
  m->globals = por_realloc(m->globals, sizeof(Value) * (size_t)cap);
  for (int i = m->globals_cap; i < cap; i++) m->globals[i] = val_nil();
  m->globals_cap = cap;
  return 0;
}

/* ================= driving execution =================================== */

static int run_init(VM *vm, int module_idx, int proto_idx, char **err) {
  ModuleObj *m = vm->mod_objs[module_idx];
  Proto *p = &vm->im->protos[proto_idx];
  if (p->arity != 0) {
    *err = por_strdup("internal: module init proto takes arguments");
    return -1;
  }
  if (p->n_upvals != 0) {
    /* run_init builds the closure with zero cells; upvalue access would
     * index past the end of the cells array */
    *err = por_strdup("internal: module init proto captures upvalues");
    return -1;
  }
  Closure *cl = closure_new(vm, proto_idx, m, 0);
  int saved_top = vm->top;
  push(vm, val_obj((Obj *)cl));
  setup_frame(vm, vm->top - 1, cl);
  if (vm->has_error) {
    if (!vm->no_trace) print_trace(vm, stderr);
    *err = vm_value_string(vm, vm->error_val);
    return -1;
  }
  if (run(vm) != 0) {
    *err = vm_value_string(vm, vm->error_val);
    vm->has_error = 0;
    return -1;
  }
  vm->top = saved_top; /* discard the snippet result */
  return 0;
}

int vm_run_program(VM *vm, char **err) {
  *err = NULL;
  for (int i = 0; i < vm->im->n_modules; i++) {
    if (run_init(vm, i, vm->im->modules[i].init_proto, err) != 0) return -1;
    if (vm->exit_requested) break;
  }
  fflush(vm->out);
  return 0;
}

int vm_run_snippet(VM *vm, int module_idx, int proto_idx, char **err) {
  *err = NULL;
  int r = run_init(vm, module_idx, proto_idx, err);
  fflush(vm->out);
  return r;
}

/* Call any callable value with interpreter semantics (debugger/embedder
 * entry point for expression evaluation). Mirrors the OP_CALL path. */
int vm_call_value(VM *vm, Value callee, const Value *args, int argc,
                  Value *out, char **err) {
  if (err) *err = NULL;
  if (out) *out = val_nil();
  /* A debugger may evaluate at an exception stop, where an error is
   * already pending (vm->has_error). The call below must neither be
   * aborted by that pending error nor clear it (clearing it would make
   * the interpreter resume mid-expression with a corrupted stack): save
   * it (rooted against GC), clear it for the duration of the call, and
   * restore it on every exit path. With no pending error this is a no-op. */
  int saved_has_error = vm->has_error;
  Value saved_error = vm->error_val;
  if (saved_has_error) {
    root_push(vm, saved_error);
    vm->has_error = 0;
  }
#define POR_CALL_RESTORE() do { \
    if (saved_has_error) { \
      vm->has_error = 1; \
      vm->error_val = saved_error; \
      root_pop(vm, 1); \
    } \
  } while (0)
  if (is_obj(callee, OBJ_NATIVE)) {
    Native *nat = (Native *)callee.o;
    if (nat->arity >= 0 && nat->arity != argc) {
      char buf[160];
      snprintf(buf, sizeof buf, "native '%s' expects %d argument%s but got %d",
               nat->name, nat->arity, nat->arity == 1 ? "" : "s", argc);
      if (err) *err = por_strdup(buf);
      POR_CALL_RESTORE();
      return -1;
    }
    Value *argv = por_calloc((size_t)(argc ? argc : 1), sizeof(Value));
    for (int i = 0; i < argc; i++) argv[i] = args[i];
    int mark = vm->n_dbg_roots;
    for (int i = 0; i < argc; i++) vm_dbg_root_push(vm, argv[i]);
    Value res = nat->fn(vm, argv, argc);
    vm->n_dbg_roots = mark;
    free(argv);
    if (vm->has_error) {
      char *msg = vm_value_string(vm, vm->error_val);
      if (err) *err = msg; else free(msg);
      vm->has_error = 0;
      POR_CALL_RESTORE();
      return -1;
    }
    if (out) *out = res;
    POR_CALL_RESTORE();
    return 0;
  }
  if (!is_obj(callee, OBJ_CLOSURE)) {
    char buf[128];
    snprintf(buf, sizeof buf, "value of type %s is not callable", vm_type_name(vm, callee));
    if (err) *err = por_strdup(buf);
    POR_CALL_RESTORE();
    return -1;
  }
  Closure *cl = (Closure *)callee.o;
  if (cl->proto_idx < 0 || cl->proto_idx >= vm->im->n_protos) {
    if (err) *err = por_strdup("internal: bad closure proto index");
    POR_CALL_RESTORE();
    return -1;
  }
  Proto *proto = &vm->im->protos[cl->proto_idx];
  if (proto->arity != argc) {
    char buf[192];
    snprintf(buf, sizeof buf, "'%s' expects %d argument%s but got %d",
             cl->proto_name ? cl->proto_name : "function",
             proto->arity, proto->arity == 1 ? "" : "s", argc);
    if (err) *err = por_strdup(buf);
    POR_CALL_RESTORE();
    return -1;
  }
  int saved_start = vm->start_depth;
  int saved_no_trace = vm->no_trace;
  int base_top = vm->top;
  vm->no_trace = 1; /* errors are reported to the embedder via *err */
  vm->start_depth = vm->nframes;
  push(vm, callee);
  for (int i = 0; i < argc; i++) push(vm, args[i]);
  setup_frame(vm, base_top, cl);
  if (vm->has_error) {
    char *msg = vm_value_string(vm, vm->error_val);
    if (err) *err = msg; else free(msg);
    vm->has_error = 0;
    vm->nframes = vm->start_depth;
    vm->top = base_top;
    vm->start_depth = saved_start;
    vm->no_trace = saved_no_trace;
    POR_CALL_RESTORE();
    return -1;
  }
  int r = run(vm);
  if (r != 0) {
    char *msg = vm_value_string(vm, vm->error_val);
    if (err) *err = msg; else free(msg);
    vm->has_error = 0;
    vm->nframes = vm->start_depth;
    vm->top = base_top;
    vm->start_depth = saved_start;
    vm->no_trace = saved_no_trace;
    POR_CALL_RESTORE();
    return -1;
  }
  Value result = val_nil();
  if (vm->top > base_top) result = pop(vm);
  vm->top = base_top;
  vm->nframes = vm->start_depth;
  vm->start_depth = saved_start;
  vm->no_trace = saved_no_trace;
  if (out) *out = result;
  POR_CALL_RESTORE();
  return 0;
#undef POR_CALL_RESTORE
}
