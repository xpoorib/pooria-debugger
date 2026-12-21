#ifndef POR_BC_H
#define POR_BC_H
/* POORIA bytecode: instruction set, in-memory image, file format constants.
 *
 * Encoding: every instruction starts with a 1-byte opcode followed by a
 * fixed operand layout (see op_operand_size / op_has_operand). The only
 * variable-length instruction is MAKE_CLOSURE:
 *
 *   MAKE_CLOSURE  u16 proto_index, u8 n_cells,
 *                 n_cells x { u8 source, u16 index }
 *     source 0 = enclosing frame local slot (must hold a cell),
 *     source 1 = enclosing closure upvalue index.
 */

#include "common.h"
#include "ast.h"   /* RecordDef */

typedef enum {
  OP_NOP = 0,
  OP_PUSH_NIL, OP_PUSH_TRUE, OP_PUSH_FALSE,
  OP_PUSH_INT,      /* u16 const */
  OP_PUSH_FLOAT,    /* u16 const */
  OP_PUSH_STR,      /* u16 const */
  OP_POP, OP_DUP,
  OP_LOAD_LOCAL,    /* u16 slot */
  OP_STORE_LOCAL,   /* u16 slot */
  OP_LOAD_CELL,     /* u16 slot (slot holds a cell) */
  OP_STORE_CELL,    /* u16 slot */
  OP_LOAD_UPVAL,    /* u16 index */
  OP_STORE_UPVAL,   /* u16 index */
  OP_LOAD_GLOBAL,   /* u16 slot */
  OP_STORE_GLOBAL,  /* u16 slot */
  OP_PUSH_MODULE,   /* u16 module index */
  OP_PUSH_NATIVE,   /* u16 const (native name) */
  OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_NEG, OP_TONUM,
  OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_NOT,
  OP_JMP,           /* i32 relative */
  OP_JMP_IF_FALSE,  /* i32 relative, pops */
  OP_JMP_IF_TRUE,   /* i32 relative, pops */
  OP_CALL,          /* u8 argc */
  OP_RET,
  OP_MAKE_CLOSURE,  /* u16 proto, u8 n_cells, cells... */
  OP_BOX,           /* pop v, push cell(v) */
  OP_NEW_LIST,      /* u16 count */
  OP_NEW_MAP,       /* u16 pair count */
  OP_NEW_RECORD,    /* u16 record index */
  OP_INDEX_GET, OP_INDEX_SET,
  OP_FIELD_GET,     /* u16 const (name) */
  OP_FIELD_SET,     /* u16 const (name) */
  OP_ITER_NEW,
  OP_ITER_NEXT,     /* i32 relative when exhausted (pops iterator) */
  OP_PUSH_TRY,      /* i32 relative to handler */
  OP_POP_TRY,
  OP_RAISE,
  /* IR-only (never appear in final bytecode) */
  OP_IR_LABEL,
  OP_IR_CAP,        /* follows MAKE_CLOSURE in IR: a=source, b=index */
  OP_COUNT
} OpCode;

/* Operand byte sizes following the opcode (MAKE_CLOSURE = -1, variable). */
int op_operand_size(OpCode op);
const char *op_name(OpCode op);

/* ---- constants ------------------------------------------------------- */
typedef enum { C_INT, C_NUM, C_STR } ConstKind;
typedef struct {
  ConstKind kind;
  int64_t i;
  double n;
  char *s;      /* NUL-terminated */
  int slen;
} Const;

/* ---- prototypes ------------------------------------------------------ */
typedef struct {
  char *name;            /* borrowed from const pool (NUL-terminated) */
  int arity;
  int n_upvals;          /* cells captured by closures of this proto */
  int max_locals;
  uint8_t *code;
  int code_len;
  uint32_t *line_off;    /* sorted code offsets */
  uint32_t *line_val;    /* matching source lines */
  int nlines;
  char **param_names;    /* borrowed from const pool */
  int nparams;
} Proto;

/* ---- modules --------------------------------------------------------- */
typedef struct {
  char *name;            /* borrowed from const pool */
  int init_proto;        /* index of the module top-level proto */
  int n_globals;         /* user globals (slots start at POR_N_PRELUDE) */
  char **global_names;   /* borrowed from const pool, n_globals entries */
} ModuleDef;

/* ---- the whole compiled program -------------------------------------- */
typedef struct {
  Const *consts; int n_consts;
  RecordDef *records; int n_records;
  Proto *protos; int n_protos;
  int cap_protos; /* allocated slots in `protos` (>= n_protos). The debugger
                     reserves headroom so evaluation protos can be appended
                     without moving the array: VM frames hold Proto* into
                     it while a program runs. */
  ModuleDef *modules; int n_modules;
  int entry_module;
  int entry_proto;
  /* Strings heap-allocated by the .pbc loader (module/proto/record names,
   * global/param/field name tables). Compiled images leave this empty:
   * their names live in the const pool or the compile-session arena. */
  Vec owned;
} Image;

void image_init(Image *im);
void image_free(Image *im);      /* frees arrays; strings belong to pool */
/* Ensure `im->protos` has room for at least `extra` more protos without
 * reallocating. Returns 0 on success, -1 on allocation failure. */
int image_reserve_protos(Image *im, int extra);

/* ---- .pbc file format ------------------------------------------------ */
#define POR_PBC_MAGIC   "POBC"
#define POR_PBC_VERSION 1
/* Hard cap on .pbc files read from disk: bounds every allocation made
 * while loading bytecode from a file (por run / por dis). */
#define POR_PBC_MAX_FILE (256u * 1024u * 1024u)

/* serialize: returns malloc'd buffer, *out_len set. NULL on OOM. */
uint8_t *pbc_serialize(const Image *im, size_t *out_len);
/* deserialize + verify. Returns 0 on success; on failure returns -1 and
 * fills *err (malloc'd message). */
Image *pbc_load(const uint8_t *data, size_t len, char **err);

/* ---- disassembler ---------------------------------------------------- */
void disasm_image(const Image *im, FILE *out);

/* ---- verifier -------------------------------------------------------- */
/* Verifies structural integrity and stack discipline. Returns 0 on success,
 * or -1 with a malloc'd error message. */
int image_verify(const Image *im, char **err);

#endif
