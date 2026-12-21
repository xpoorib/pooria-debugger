/* POORIA disassembler: pretty-prints an Image (used by `por dis`). */

#include "bc.h"
#include <inttypes.h>

static void print_const(FILE *out, const Image *im, int idx) {
  if (idx < 0 || idx >= im->n_consts) { fprintf(out, "<bad const>"); return; }
  const Const *c = &im->consts[idx];
  switch (c->kind) {
    case C_INT: fprintf(out, "%" PRId64, c->i); break;
    case C_NUM: fprintf(out, "%g", c->n); break;
    case C_STR: fprintf(out, "\"%s\"", c->s); break;
  }
}

void disasm_image(const Image *im, FILE *out) {
  fprintf(out, "; POORIA bytecode: %d constant(s), %d record(s), %d proto(s), %d module(s)\n",
          im->n_consts, im->n_records, im->n_protos, im->n_modules);
  for (int i = 0; i < im->n_consts; i++) {
    fprintf(out, "  const %d = ", i);
    print_const(out, im, i);
    fprintf(out, "\n");
  }
  for (int i = 0; i < im->n_records; i++) {
    const RecordDef *r = &im->records[i];
    fprintf(out, "  record %d = %s {", i, r->name);
    for (int j = 0; j < r->nfields; j++)
      fprintf(out, "%s %s%s", j ? "," : "", r->field_names[j], j == r->nfields - 1 ? "" : "");
    fprintf(out, "}\n");
  }
  for (int i = 0; i < im->n_modules; i++) {
    const ModuleDef *m = &im->modules[i];
    fprintf(out, "  module %d = %s (init proto %d, %d user globals)\n",
            i, m->name, m->init_proto, m->n_globals);
  }

  for (int pi = 0; pi < im->n_protos; pi++) {
    const Proto *p = &im->protos[pi];
    fprintf(out, "\nproto #%d  name=%s  arity=%d  upvals=%d  max_locals=%d  code=%d bytes\n",
            pi, p->name, p->arity, p->n_upvals, p->max_locals, p->code_len);
    for (int j = 0; j < p->nparams; j++)
      fprintf(out, "  param %d: %s\n", j, p->param_names[j]);

    const uint8_t *c = p->code;
    int pos = 0;
    while (pos < p->code_len) {
      uint8_t op = c[pos];
      int line = 0;
      int lo = 0, hi = p->nlines - 1, best = -1;
      while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (p->line_off[mid] <= (uint32_t)pos) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
      }
      if (best >= 0) line = (int)p->line_val[best];

      fprintf(out, "  %04d  ", pos);
      if (line) fprintf(out, "[%3d] ", line);
      else fprintf(out, "      ");

      if (op >= OP_COUNT || op == OP_IR_LABEL || op == OP_IR_CAP) {
        fprintf(out, "?? 0x%02x\n", op);
        break;
      }
      fprintf(out, "%-16s", op_name((OpCode)op));
      int sz;
      switch (op) {
        case OP_PUSH_INT: case OP_PUSH_FLOAT: case OP_PUSH_STR:
        case OP_PUSH_NATIVE: {
          uint16_t k = (uint16_t)(c[pos + 1] | (c[pos + 2] << 8));
          fprintf(out, " %d ; ", k);
          print_const(out, im, k);
          sz = 3;
          break;
        }
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_CELL:
        case OP_STORE_CELL: case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
        case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
          fprintf(out, " %d", c[pos + 1] | (c[pos + 2] << 8));
          sz = 3;
          break;
        case OP_PUSH_MODULE:
          fprintf(out, " %d ; %s", c[pos + 1] | (c[pos + 2] << 8),
                  (c[pos + 1] | (c[pos + 2] << 8)) < im->n_modules
                      ? im->modules[c[pos + 1] | (c[pos + 2] << 8)].name : "?");
          sz = 3;
          break;
        case OP_NEW_RECORD:
          fprintf(out, " %d", c[pos + 1] | (c[pos + 2] << 8));
          sz = 3;
          break;
        case OP_FIELD_GET: case OP_FIELD_SET: {
          uint16_t k = (uint16_t)(c[pos + 1] | (c[pos + 2] << 8));
          fprintf(out, " ");
          print_const(out, im, k);
          sz = 3;
          break;
        }
        case OP_NEW_LIST: case OP_NEW_MAP:
          fprintf(out, " %d", c[pos + 1] | (c[pos + 2] << 8));
          sz = 3;
          break;
        case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
        case OP_ITER_NEXT: case OP_PUSH_TRY: {
          int32_t rel = (int32_t)((uint32_t)c[pos + 1] | ((uint32_t)c[pos + 2] << 8) |
                                  ((uint32_t)c[pos + 3] << 16) | ((uint32_t)c[pos + 4] << 24));
          fprintf(out, " %d -> %d", rel, pos + 5 + rel);
          sz = 5;
          break;
        }
        case OP_CALL:
          fprintf(out, " argc=%d", c[pos + 1]);
          sz = 2;
          break;
        case OP_MAKE_CLOSURE: {
          uint16_t pidx = (uint16_t)(c[pos + 1] | (c[pos + 2] << 8));
          int nc = c[pos + 3];
          fprintf(out, " proto=%d cells=%d", pidx, nc);
          sz = 4;
          for (int k = 0; k < nc; k++) {
            uint8_t src = c[pos + sz];
            uint16_t idx = (uint16_t)(c[pos + sz + 1] | (c[pos + sz + 2] << 8));
            fprintf(out, " [%s %d]", src == 0 ? "local" : "upval", idx);
            sz += 3;
          }
          break;
        }
        default:
          sz = 1 + op_operand_size((OpCode)op);
          if (sz < 1) sz = 1;
          break;
      }
      fprintf(out, "\n");
      pos += sz;
    }
  }
}
