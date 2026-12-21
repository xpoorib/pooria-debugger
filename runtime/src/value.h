#ifndef POR_VALUE_H
#define POR_VALUE_H
/* POORIA runtime values, objects and the garbage collector.
 *
 * Value is a 16-byte tagged slot: scalars (Nil/Bool/Int/Num) are stored
 * inline; everything else is a heap object (Obj) managed by a
 * mark-and-sweep collector rooted at the VM stack, frames and modules.
 */

#include "bc.h"

typedef enum { VAL_NIL = 0, VAL_BOOL, VAL_INT, VAL_NUM, VAL_OBJ } ValTag;

typedef struct Obj Obj;
typedef struct VM VM;

typedef struct {
  uint8_t tag;
  union {
    int64_t i;
    double n;
    int b;
    Obj *o;
  };
} Value;

typedef enum {
  OBJ_STR, OBJ_LIST, OBJ_MAP, OBJ_REC, OBJ_CLOSURE, OBJ_CELL,
  OBJ_MODULE, OBJ_ERROR, OBJ_ITER, OBJ_NATIVE
} ObjKind;

struct Obj {
  uint8_t kind;
  uint8_t marked;
  size_t size;   /* exact gc_alloc size, for exact sweep accounting */
  Obj *next;
};

/* ---- concrete objects ------------------------------------------------- */
typedef struct {
  Obj obj;
  int len;          /* bytes */
  uint32_t hash;
  char bytes[];     /* UTF-8, NUL-terminated (len+1 bytes) */
} Str;

typedef struct {
  Obj obj;
  Value *items;
  int len, cap;
} List;

typedef struct {
  Obj obj;
  Value *keys;
  Value *vals;
  uint8_t *state;   /* 0 empty, 1 full, 2 tombstone */
  int len, cap;     /* cap = power of two */
} Map;

typedef struct {
  Obj obj;
  int rec_idx;      /* index in Image.records (stable across image growth) */
  Value *fields;    /* records[rec_idx].nfields entries */
} Rec;

typedef struct {
  Obj obj;
  int proto_idx;          /* index in Image.protos (stable across growth) */
  const char *proto_name; /* borrowed pool string (stable) */
  struct ModuleObj *mod;
  Value *cells;
  int ncells;
} Closure;

typedef struct {
  Obj obj;
  Value v;
} Cell;

typedef struct ModuleObj {
  Obj obj;
  int idx;                /* index in Image.modules (stable) */
  Value *globals;         /* POR_N_PRELUDE + modules[idx].n_globals */
  int globals_cap;
  Str *name;
} ModuleObj;

typedef struct {
  Obj obj;
  Value message;   /* Text */
  Value kind;      /* Text */
} ErrObj;

typedef enum { ITER_LIST, ITER_MAP, ITER_TEXT } IterKind;
typedef struct {
  Obj obj;
  IterKind ikind;
  Value target;
  int64_t pos;     /* list index / map table slot / text byte offset */
} Iter;

/* Native function signature: returns a value; on failure call
 * vm_raise(...) first (vm->has_error is then set) and return NIL. */
typedef Value (*NativeFn)(VM *vm, Value *args, int argc);

typedef struct {
  Obj obj;
  const char *name;   /* registry name (static) */
  NativeFn fn;
  int arity;          /* -1 = variadic */
} Native;

/* ---- constructors ----------------------------------------------------- */
static inline Value val_nil(void) { Value v; v.tag = VAL_NIL; v.i = 0; return v; }
static inline Value val_bool(int b) { Value v; v.tag = VAL_BOOL; v.b = !!b; return v; }
static inline Value val_int(int64_t i) { Value v; v.tag = VAL_INT; v.i = i; return v; }
static inline Value val_num(double n) { Value v; v.tag = VAL_NUM; v.n = n; return v; }
static inline Value val_obj(void *o) { Value v; v.tag = VAL_OBJ; v.o = (Obj *)o; return v; }

static inline int is_nil(Value v) { return v.tag == VAL_NIL; }
static inline int is_obj(Value v, ObjKind k) {
  return v.tag == VAL_OBJ && v.o && v.o->kind == k;
}

/* ---- allocation (GC-tracked) ------------------------------------------ */
Obj *gc_alloc(VM *vm, size_t size, ObjKind kind);
Str *str_new(VM *vm, const char *bytes, int len);
Str *str_concat(VM *vm, Str *a, Str *b);
List *list_new(VM *vm, int cap_hint);
Map *map_new(VM *vm, int cap_hint);
Rec *rec_new(VM *vm, int rec_idx);
Closure *closure_new(VM *vm, int proto_idx, ModuleObj *mod, int ncells);
Cell *cell_new(VM *vm, Value v);
ErrObj *error_new(VM *vm, Value message, Value kind);

void list_push_value(VM *vm, List *l, Value v);
void map_set(VM *vm, Map *m, Value k, Value v); /* raises on bad key */
int map_get(Map *m, Value k, Value *out);       /* 1 if present */
int map_delete(Map *m, Value k);

/* ---- equality / hashing ---------------------------------------------- */
int value_eq(Value a, Value b);
uint32_t value_hash(Value k, int *ok); /* ok=0 when unhashable */

/* ---- formatting ------------------------------------------------------- */
/* Writes the canonical representation into buf. */
void value_to_text(VM *vm, Value v, Buf *b);

/* ---- GC --------------------------------------------------------------- */
void gc_collect(VM *vm);
void gc_mark_value(VM *vm, Value v);
void gc_mark_obj(VM *vm, Obj *o);

/* ---- UTF-8 helpers (Text is a sequence of code points) ---------------- */
int utf8_seq_len(unsigned char c);
int str_char_count(const Str *s);          /* code points */
/* byte offset of code point index (clamped to len); returns byte offset */
int str_byte_index(const Str *s, int cp_index);
/* length in bytes of the code point starting at byte off (>=1) */
int str_char_at(const Str *s, int byte_off, int *out_cp_len);

#endif
