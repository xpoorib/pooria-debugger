#include "ir.h"

void ir_init(IRBuf *ir) { ir->inst = NULL; ir->n = ir->cap = 0; }
void ir_free(IRBuf *ir) { free(ir->inst); ir_init(ir); }

void ir_emit(IRBuf *ir, int op, int a, int b, int c, int line) {
  if (ir->n == ir->cap) {
    ir->cap = ir->cap ? ir->cap * 2 : 64;
    ir->inst = por_realloc(ir->inst, sizeof(IRInst) * (size_t)ir->cap);
  }
  IRInst *in = &ir->inst[ir->n++];
  in->op = op;
  in->a = a;
  in->b = b;
  in->c = c;
  in->line = line;
}

static int label_counter = 1;
int ir_new_label(void) { return label_counter++; }

int ir_place_label(IRBuf *ir, int label, int line) {
  ir_emit(ir, OP_IR_LABEL, label, 0, 0, line);
  return label;
}

/* ---- encoding helpers (little-endian) -------------------------------- */
static void put_u8(uint8_t *p, uint8_t v) { *p = v; }
static void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_u32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_i32(uint8_t *p, int32_t v) { put_u32(p, (uint32_t)v); }

/* Instruction byte size at IR position i (labels/caps consume 0). */
static int ir_inst_size(const IRInst *in) {
  switch (in->op) {
    case OP_IR_LABEL: return 0;
    case OP_IR_CAP: return 0;              /* folded into MAKE_CLOSURE */
    case OP_MAKE_CLOSURE: return 4 + in->b * 3;
    default: {
      int os = op_operand_size((OpCode)in->op);
      return os < 0 ? 0 : 1 + os;
    }
  }
}

int ir_lower(const IRBuf *ir, uint8_t **out_code, int *out_len,
             uint32_t **out_lo, uint32_t **out_lv, int *out_nl, char **err) {
  /* pass 1: offsets and label placement */
  int *offs = por_calloc((size_t)ir->n + 1, sizeof(int));
  int max_label = 0;
  for (int i = 0; i < ir->n; i++) {
    if (ir->inst[i].op == OP_IR_LABEL && ir->inst[i].a > max_label)
      max_label = ir->inst[i].a;
  }
  int *label_off = por_calloc((size_t)max_label + 2, sizeof(int));
  for (int i = 0; i <= max_label + 1; i++) label_off[i] = -1;

  int total = 0;
  for (int i = 0; i < ir->n; i++) {
    offs[i] = total;
    if (ir->inst[i].op == OP_IR_LABEL) {
      if (ir->inst[i].a <= 0 || ir->inst[i].a > max_label || label_off[ir->inst[i].a] != -1) {
        if (err) *err = por_strdup("internal: bad or duplicate label");
        free(offs); free(label_off);
        return -1;
      }
      label_off[ir->inst[i].a] = total;
    }
    total += ir_inst_size(&ir->inst[i]);
  }

  /* pass 2: emit */
  uint8_t *code = por_alloc((size_t)total + 1);
  uint32_t *lo = por_alloc(sizeof(uint32_t) * (size_t)(ir->n + 1));
  uint32_t *lv = por_alloc(sizeof(uint32_t) * (size_t)(ir->n + 1));
  int nl = 0;
  int pos = 0, last_line = -1;

  for (int i = 0; i < ir->n; i++) {
    const IRInst *in = &ir->inst[i];
    if (in->op == OP_IR_LABEL) continue;
    if (in->op == OP_IR_CAP) continue; /* handled with MAKE_CLOSURE */

    if (in->line != last_line) {
      lo[nl] = (uint32_t)pos;
      lv[nl] = (uint32_t)(in->line > 0 ? in->line : 0);
      nl++;
      last_line = in->line;
    }

    uint8_t *p = code + pos;
    p[0] = (uint8_t)in->op;
    int sz = ir_inst_size(in);

    switch (in->op) {
      case OP_MAKE_CLOSURE: {
        put_u16(p + 1, (uint16_t)in->a);
        put_u8(p + 3, (uint8_t)in->b);
        int o = 4;
        for (int k = 0; k < in->b; k++) {
          if (i + 1 + k >= ir->n || ir->inst[i + 1 + k].op != OP_IR_CAP) {
            if (err) *err = por_strdup("internal: missing capture data");
            free(offs); free(label_off); free(code); free(lo); free(lv);
            return -1;
          }
          const IRInst *cap = &ir->inst[i + 1 + k];
          put_u8(p + o, (uint8_t)cap->a);
          put_u16(p + o + 1, (uint16_t)cap->b);
          o += 3;
        }
        i += in->b; /* skip CAP insts */
        break;
      }
      case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
      case OP_ITER_NEXT: case OP_PUSH_TRY: {
        int target = in->a;
        if (target <= 0 || target > max_label || label_off[target] == -1) {
          if (err) *err = por_strdup("internal: jump to unplaced label");
          free(offs); free(label_off); free(code); free(lo); free(lv);
          return -1;
        }
        int32_t rel = (int32_t)label_off[target] - (int32_t)(pos + sz);
        put_i32(p + 1, rel);
        break;
      }
      default: {
        int os = op_operand_size((OpCode)in->op);
        if (os == 2) put_u16(p + 1, (uint16_t)in->a);
        else if (os == 4) put_u32(p + 1, (uint32_t)in->a);
        else if (os == 1) put_u8(p + 1, (uint8_t)in->a);
        break;
      }
    }
    pos += sz;
  }

  free(offs);
  free(label_off);
  *out_code = code;
  *out_len = total;
  if (out_lo) { *out_lo = lo; *out_lv = lv; *out_nl = nl; }
  else { free(lo); free(lv); }
  return 0;
}
