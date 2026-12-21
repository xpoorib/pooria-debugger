#include "bc.h"

int image_reserve_protos(Image *im, int extra) {
  if (extra <= 0) return 0;
  int need = im->n_protos + extra;
  if (need <= im->cap_protos) return 0;
  int cap = im->cap_protos ? im->cap_protos : 8;
  while (cap < need) cap *= 2;
  Proto *np = por_realloc(im->protos, sizeof(Proto) * (size_t)cap);
  if (!np) return -1;
  for (int i = im->cap_protos; i < cap; i++) {
    memset(&np[i], 0, sizeof(Proto));
  }
  im->protos = np;
  im->cap_protos = cap;
  return 0;
}

static const int8_t OP_SIZES[OP_COUNT] = {
  /* NOP */ 0,
  /* PUSH_NIL TRUE FALSE */ 0, 0, 0,
  /* PUSH_INT FLOAT STR */ 2, 2, 2,
  /* POP DUP */ 0, 0,
  /* LOAD/STORE LOCAL CELL UPVAL GLOBAL */ 2, 2, 2, 2, 2, 2, 2, 2,
  /* PUSH_MODULE NATIVE */ 2, 2,
  /* ADD SUB MUL DIV MOD NEG TONUM */ 0, 0, 0, 0, 0, 0, 0,
  /* EQ NE LT LE GT GE NOT */ 0, 0, 0, 0, 0, 0, 0,
  /* JMP JMP_IF_FALSE JMP_IF_TRUE */ 4, 4, 4,
  /* CALL RET */ 1, 0,
  /* MAKE_CLOSURE */ -1,
  /* BOX */ 0,
  /* NEW_LIST NEW_MAP NEW_RECORD */ 2, 2, 2,
  /* INDEX_GET INDEX_SET */ 0, 0,
  /* FIELD_GET SET */ 2, 2,
  /* ITER_NEW ITER_NEXT */ 0, 4,
  /* PUSH_TRY POP_TRY RAISE */ 4, 0, 0,
  /* IR_LABEL IR_CAP */ 0, 0,
};

int op_operand_size(OpCode op) {
  if ((int)op < 0 || (int)op >= OP_COUNT) return 0;
  return OP_SIZES[op];
}

static const char *OP_NAMES[OP_COUNT] = {
  "nop", "push_nil", "push_true", "push_false",
  "push_int", "push_float", "push_str",
  "pop", "dup",
  "load_local", "store_local", "load_cell", "store_cell",
  "load_upval", "store_upval", "load_global", "store_global",
  "push_module", "push_native",
  "add", "sub", "mul", "div", "mod", "neg", "tonum",
  "eq", "ne", "lt", "le", "gt", "ge", "not",
  "jmp", "jmp_if_false", "jmp_if_true",
  "call", "ret",
  "make_closure", "box",
  "new_list", "new_map", "new_record",
  "index_get", "index_set",
  "field_get", "field_set",
  "iter_new", "iter_next",
  "push_try", "pop_try", "raise",
  "@label", "@cap",
};

const char *op_name(OpCode op) {
  if ((int)op < 0 || (int)op >= OP_COUNT) return "?op?";
  return OP_NAMES[op];
}

void image_init(Image *im) { memset(im, 0, sizeof *im); vec_init(&im->owned); }

void image_free(Image *im) {
  for (int i = 0; i < im->n_consts; i++) free(im->consts[i].s);
  free(im->consts);
  for (int i = 0; i < im->n_protos; i++) {
    free(im->protos[i].code);
    free(im->protos[i].line_off);
    free(im->protos[i].line_val);
    /* param_names borrow const-pool strings */
    free(im->protos[i].param_names);
  }
  free(im->protos);
  for (int i = 0; i < im->n_records; i++) {
    /* field_names borrow const-pool strings */
    free(im->records[i].field_names);
    free(im->records[i].field_len);
    free(im->records[i].field_types);
  }
  free(im->records);
  for (int i = 0; i < im->n_modules; i++) free(im->modules[i].global_names);
  free(im->modules);
  for (int i = 0; i < im->owned.len; i++) free(im->owned.items[i]);
  vec_free(&im->owned);
  memset(im, 0, sizeof *im);
}
