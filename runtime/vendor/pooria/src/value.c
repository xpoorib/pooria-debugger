#include "vm.h"

/* ---- object allocation ------------------------------------------------ */

Obj *gc_alloc(VM *vm, size_t size, ObjKind kind) {
  /* POR_GC_STRESS=1 collects before every allocation: a root-tracking
   * regression turns into an immediate use-after-free (ASan-visible) */
  if (vm->bytes_alloc + size > vm->next_gc || vm->gc_stress)
    gc_collect(vm);
  Obj *o = por_calloc(1, size);
  o->kind = (uint8_t)kind;
  o->marked = 0;
  o->size = size;
  o->next = vm->objects;
  vm->objects = o;
  vm->bytes_alloc += size;
  return o;
}

Str *str_new(VM *vm, const char *bytes, int len) {
  Str *s = (Str *)gc_alloc(vm, sizeof(Str) + (size_t)len + 1, OBJ_STR);
  s->len = len;
  if (len > 0) memcpy(s->bytes, bytes, (size_t)len);
  s->bytes[len] = 0;
  /* FNV-1a */
  uint32_t h = 2166136261u;
  for (int i = 0; i < len; i++) { h ^= (uint8_t)s->bytes[i]; h *= 16777619u; }
  s->hash = h;
  return s;
}

Str *str_concat(VM *vm, Str *a, Str *b) {
  if ((int64_t)a->len + (int64_t)b->len > 2147483647) {
    vm_raise_msg(vm, "fault", "text too large to concatenate");
    return NULL;
  }
  int n = a->len + b->len;
  Str *s = (Str *)gc_alloc(vm, sizeof(Str) + (size_t)n + 1, OBJ_STR);
  s->len = n;
  memcpy(s->bytes, a->bytes, (size_t)a->len);
  memcpy(s->bytes + a->len, b->bytes, (size_t)b->len);
  s->bytes[n] = 0;
  uint32_t h = 2166136261u;
  for (int i = 0; i < n; i++) { h ^= (uint8_t)s->bytes[i]; h *= 16777619u; }
  s->hash = h;
  return s;
}

List *list_new(VM *vm, int cap_hint) {
  List *l = (List *)gc_alloc(vm, sizeof(List), OBJ_LIST);
  l->len = 0;
  l->cap = cap_hint > 0 ? cap_hint : 4;
  l->items = por_calloc((size_t)l->cap, sizeof(Value));
  return l;
}

Map *map_new(VM *vm, int cap_hint) {
  Map *m = (Map *)gc_alloc(vm, sizeof(Map), OBJ_MAP);
  int cap = 8;
  while (cap < cap_hint * 2) cap *= 2;
  m->cap = cap;
  m->len = 0;
  m->keys = por_calloc((size_t)cap, sizeof(Value));
  m->vals = por_calloc((size_t)cap, sizeof(Value));
  m->state = por_calloc((size_t)cap, 1);
  return m;
}

Rec *rec_new(VM *vm, int rec_idx) {
  Rec *r = (Rec *)gc_alloc(vm, sizeof(Rec), OBJ_REC);
  r->rec_idx = rec_idx;
  int nf = vm->im->records[rec_idx].nfields;
  r->fields = por_calloc((size_t)(nf > 0 ? nf : 1), sizeof(Value));
  return r;
}

Closure *closure_new(VM *vm, int proto_idx, ModuleObj *mod, int ncells) {
  Closure *c = (Closure *)gc_alloc(vm, sizeof(Closure), OBJ_CLOSURE);
  c->proto_idx = proto_idx;
  c->proto_name = vm->im->protos[proto_idx].name;
  c->mod = mod;
  c->ncells = ncells;
  c->cells = por_calloc(ncells > 0 ? (size_t)ncells : 1, sizeof(Value));
  return c;
}

Cell *cell_new(VM *vm, Value v) {
  Cell *c = (Cell *)gc_alloc(vm, sizeof(Cell), OBJ_CELL);
  c->v = v;
  return c;
}

ErrObj *error_new(VM *vm, Value message, Value kind) {
  ErrObj *e = (ErrObj *)gc_alloc(vm, sizeof(ErrObj), OBJ_ERROR);
  e->message = message;
  e->kind = kind;
  return e;
}

void list_push_value(VM *vm, List *l, Value v) {
  (void)vm;
  if (l->len == l->cap) {
    l->cap *= 2;
    l->items = por_realloc(l->items, sizeof(Value) * (size_t)l->cap);
  }
  l->items[l->len++] = v;
}

/* ---- map -------------------------------------------------------------- */

uint32_t value_hash(Value k, int *ok) {
  *ok = 1;
  switch (k.tag) {
    case VAL_NIL: return 0x9e3779b9u;
    case VAL_BOOL: return k.b ? 0x85ebca6bu : 0xc2b2ae35u;
    case VAL_INT: {
      uint64_t x = (uint64_t)k.i;
      x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
      x ^= x >> 33;
      return (uint32_t)x;
    }
    case VAL_OBJ:
      if (k.o->kind == OBJ_STR) return ((Str *)k.o)->hash;
      *ok = 0;
      return 0;
    default:
      *ok = 0;
      return 0;
  }
}

static int key_eq(Value a, Value b) { return value_eq(a, b); }

static void map_grow(Map *m) {
  /* grow: rehash everything (no tombstones survive) */
  int oldcap = m->cap;
  Value *ok_ = m->keys, *ov = m->vals;
  uint8_t *os = m->state;
  m->cap *= 2;
  m->keys = por_calloc((size_t)m->cap, sizeof(Value));
  m->vals = por_calloc((size_t)m->cap, sizeof(Value));
  m->state = por_calloc((size_t)m->cap, 1);
  m->len = 0;
  for (int i = 0; i < oldcap; i++)
    if (os[i] == 1) {
      /* re-insert directly (the fresh table has no tombstones) */
      int ok = 0;
      uint32_t mask = (uint32_t)m->cap - 1;
      uint32_t t = value_hash(ok_[i], &ok) & mask;
      while (m->state[t] != 0) t = (t + 1) & mask;
      m->state[t] = 1;
      m->keys[t] = ok_[i];
      m->vals[t] = ov[i];
      m->len++;
    }
  free(ok_); free(ov); free(os);
}

void map_set(VM *vm, Map *m, Value k, Value v) {
  int ok = 0;
  uint32_t h = value_hash(k, &ok);
  if (!ok) { vm_raise_msg(vm, "fault", "this value cannot be a map key"); return; }
  if ((m->len + 1) * 4 >= m->cap * 3) {
    map_grow(m);
    h = value_hash(k, &ok);
  }
  uint32_t mask = (uint32_t)m->cap - 1;
  uint32_t i = h & mask;
  int first_tomb = -1;
  int slot = -1;
  /* Probe bounded by the table size: a table with no empty slot (live +
   * tombstones fill it) must terminate and reuse a tombstone, otherwise
   * insert-after-delete-all would spin forever. */
  for (uint32_t probes = 0; probes < (uint32_t)m->cap; probes++) {
    if (m->state[i] == 0) { slot = first_tomb >= 0 ? first_tomb : (int)i; break; }
    if (m->state[i] == 1 && key_eq(m->keys[i], k)) {
      m->vals[i] = v;
      return;
    }
    if (m->state[i] == 2 && first_tomb < 0) first_tomb = (int)i;
    i = (i + 1) & mask;
  }
  if (slot < 0) slot = first_tomb;      /* full table: reuse a tombstone */
  if (slot < 0) {                        /* unreachable: growth keeps len < cap */
    map_grow(m);
    h = value_hash(k, &ok);
    i = h & mask;
    while (m->state[i] != 0) i = (i + 1) & mask;
    slot = (int)i;
  }
  if (m->state[slot] != 1) m->len++;
  m->state[slot] = 1;
  m->keys[slot] = k;
  m->vals[slot] = v;
}

int map_get(Map *m, Value k, Value *out) {
  int ok = 0;
  uint32_t h = value_hash(k, &ok);
  if (!ok) return 0;
  uint32_t mask = (uint32_t)m->cap - 1;
  uint32_t i = h & mask;
  /* bounded probe: a tombstone-only table must not spin forever */
  for (uint32_t probes = 0; probes < (uint32_t)m->cap; probes++) {
    if (m->state[i] == 0) return 0;
    if (m->state[i] == 1 && key_eq(m->keys[i], k)) {
      *out = m->vals[i];
      return 1;
    }
    i = (i + 1) & mask;
  }
  return 0;
}

int map_delete(Map *m, Value k) {
  int ok = 0;
  uint32_t h = value_hash(k, &ok);
  if (!ok) return 0;
  uint32_t mask = (uint32_t)m->cap - 1;
  uint32_t i = h & mask;
  /* bounded probe: a tombstone-only table must not spin forever */
  for (uint32_t probes = 0; probes < (uint32_t)m->cap; probes++) {
    if (m->state[i] == 0) return 0;
    if (m->state[i] == 1 && key_eq(m->keys[i], k)) {
      m->state[i] = 2;
      m->len--;
      return 1;
    }
    i = (i + 1) & mask;
  }
  return 0;
}

/* ---- equality --------------------------------------------------------- */

int value_eq(Value a, Value b) {
  if (a.tag != b.tag) {
    /* Int and Num never compare equal across tags (no coercion) */
    return 0;
  }
  switch (a.tag) {
    case VAL_NIL: return 1;
    case VAL_BOOL: return !!a.b == !!b.b;
    case VAL_INT: return a.i == b.i;
    case VAL_NUM: return a.n == b.n;
    case VAL_OBJ: {
      if (a.o == b.o) return 1;
      if (a.o->kind != b.o->kind) return 0;
      if (a.o->kind == OBJ_STR) {
        Str *x = (Str *)a.o, *y = (Str *)b.o;
        return x->len == y->len && memcmp(x->bytes, y->bytes, (size_t)x->len) == 0;
      }
      return 0; /* containers compare by identity */
    }
  }
  return 0;
}

/* ---- UTF-8 ------------------------------------------------------------ */

int utf8_seq_len(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1; /* invalid byte: treat as single */
}

int str_char_count(const Str *s) {
  int n = 0;
  for (int i = 0; i < s->len; i++)
    if (((unsigned char)s->bytes[i] & 0xC0) != 0x80) n++;
  return n;
}

int str_byte_index(const Str *s, int cp_index) {
  if (cp_index <= 0) return 0;
  int n = 0;
  for (int i = 0; i < s->len;) {
    if (((unsigned char)s->bytes[i] & 0xC0) != 0x80) {
      if (n == cp_index) return i;
      n++;
    }
    i++;
  }
  return s->len;
}

int str_char_at(const Str *s, int byte_off, int *out_cp_len) {
  if (byte_off < 0 || byte_off >= s->len) { *out_cp_len = 0; return 0; }
  int l = utf8_seq_len((unsigned char)s->bytes[byte_off]);
  if (byte_off + l > s->len) l = 1;
  *out_cp_len = l;
  return 1;
}

/* ---- formatting ------------------------------------------------------- */

static void fmt_num(double d, Buf *b) {
  if (d != d) { buf_puts(b, "nan"); return; }
  if (d == 1.0 / 0.0) { buf_puts(b, "inf"); return; }
  if (d == -1.0 / 0.0) { buf_puts(b, "-inf"); return; }
  if (d == (double)(int64_t)d && d < 1e15 && d > -1e15) {
    buf_printf(b, "%lld.0", (long long)(int64_t)d);
  } else {
    char tmp[40];
    snprintf(tmp, sizeof tmp, "%.17g", d);
    /* trim to shortest round-trip-ish representation */
    double back = strtod(tmp, NULL);
    if (back == d) {
      snprintf(tmp, sizeof tmp, "%.15g", d);
      back = strtod(tmp, NULL);
      if (back == d) snprintf(tmp, sizeof tmp, "%.14g", d);
    }
    buf_puts(b, tmp);
  }
}

/* Depth-limited so cyclic or pathologically nested values print a
 * bounded representation instead of recursing forever (a list that
 * contains itself used to crash the runtime with a stack overflow). */
#define VTT_MAX_DEPTH 64
static void value_to_text_d(VM *vm, Value v, Buf *b, int depth) {
  switch (v.tag) {
    case VAL_NIL: buf_puts(b, "nil"); break;
    case VAL_BOOL: buf_puts(b, v.b ? "true" : "false"); break;
    case VAL_INT: buf_printf(b, "%lld", (long long)v.i); break;
    case VAL_NUM: fmt_num(v.n, b); break;
    case VAL_OBJ:
      switch (v.o->kind) {
        case OBJ_STR:
          buf_write(b, ((Str *)v.o)->bytes, (size_t)((Str *)v.o)->len);
          break;
        case OBJ_LIST: {
          List *l = (List *)v.o;
          if (depth >= VTT_MAX_DEPTH) { buf_puts(b, "[...]"); break; }
          buf_putc(b, '[');
          for (int i = 0; i < l->len; i++) {
            if (i) buf_puts(b, ", ");
            value_to_text_d(vm, l->items[i], b, depth + 1);
          }
          buf_putc(b, ']');
          break;
        }
        case OBJ_MAP: {
          Map *m = (Map *)v.o;
          if (depth >= VTT_MAX_DEPTH) { buf_puts(b, "{...}"); break; }
          buf_putc(b, '{');
          int first = 1;
          for (int i = 0; i < m->cap; i++) {
            if (m->state[i] != 1) continue;
            if (!first) buf_puts(b, ", ");
            first = 0;
            Value k = m->keys[i];
            if (k.tag == VAL_OBJ && k.o->kind == OBJ_STR) {
              buf_putc(b, '"');
              value_to_text_d(vm, k, b, depth + 1);
              buf_putc(b, '"');
            } else value_to_text_d(vm, k, b, depth + 1);
            buf_puts(b, ": ");
            value_to_text_d(vm, m->vals[i], b, depth + 1);
          }
          buf_putc(b, '}');
          break;
        }
        case OBJ_REC: {
          Rec *r = (Rec *)v.o;
          RecordDef *def = &vm->im->records[r->rec_idx];
          if (depth >= VTT_MAX_DEPTH) {
            buf_puts(b, def->name);
            buf_puts(b, " { ... }");
            break;
          }
          buf_puts(b, def->name);
          buf_puts(b, " { ");
          for (int i = 0; i < def->nfields; i++) {
            if (i) buf_puts(b, ", ");
            buf_puts(b, def->field_names[i]);
            buf_puts(b, ": ");
            value_to_text_d(vm, r->fields[i], b, depth + 1);
          }
          buf_puts(b, " }");
          break;
        }
        case OBJ_CLOSURE: {
          Closure *c = (Closure *)v.o;
          buf_printf(b, "<function %s>", c->proto_name ? c->proto_name : "?");
          break;
        }
        case OBJ_NATIVE: buf_printf(b, "<native %s>", ((Native *)v.o)->name); break;
        case OBJ_CELL:
          if (depth >= VTT_MAX_DEPTH) buf_puts(b, "...");
          else value_to_text_d(vm, ((Cell *)v.o)->v, b, depth + 1);
          break;
        case OBJ_MODULE: buf_printf(b, "<module %s>", ((ModuleObj *)v.o)->name->bytes); break;
        case OBJ_ERROR: {
          ErrObj *e = (ErrObj *)v.o;
          if (depth >= VTT_MAX_DEPTH) { buf_puts(b, "Error: ..."); break; }
          buf_puts(b, "Error: ");
          value_to_text_d(vm, e->message, b, depth + 1);
          break;
        }
        case OBJ_ITER: buf_puts(b, "<iterator>"); break;
      }
      break;
  }
}

void value_to_text(VM *vm, Value v, Buf *b) {
  value_to_text_d(vm, v, b, 0);
}
