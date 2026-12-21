#ifndef POR_IR_H
#define POR_IR_H
/* POORIA IR (POIR): a linear, label-annotated intermediate representation
 * produced by codegen and lowered to bytecode by lower.c.
 *
 * The IR is structurally identical to bytecode except:
 *   - jumps carry symbolic label ids (OP_IR_LABEL marks label positions),
 *   - MAKE_CLOSURE is followed by OP_IR_CAP pseudo-instructions,
 *   - no encoding decisions are made yet (lower.c assigns offsets).
 */

#include "bc.h"

typedef struct {
  int op;        /* OpCode */
  int a, b, c;   /* operands (meaning per op) */
  int line;      /* source line */
} IRInst;

typedef struct {
  IRInst *inst;
  int n, cap;
} IRBuf;

void ir_init(IRBuf *ir);
void ir_free(IRBuf *ir);
void ir_emit(IRBuf *ir, int op, int a, int b, int c, int line);
int ir_new_label(void);              /* global label id */
int ir_place_label(IRBuf *ir, int label, int line);

/* Lower an IR buffer into bytecode (malloc'd) plus a line table.
 * Returns 0 on success. Line outputs may be NULL if not needed. */
int ir_lower(const IRBuf *ir, uint8_t **out_code, int *out_len,
             uint32_t **out_lo, uint32_t **out_lv, int *out_nl, char **err);

#endif
