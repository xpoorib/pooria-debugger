#include "bc.h"

/* The POORIA bytecode verifier.
 *
 * 1. Structural pass  - every byte of every proto decodes as instructions,
 *                       operands are in bounds (constants, slots, modules,
 *                       records, prototypes), capture lists are consistent
 *                       with their parent frame.
 * 2. Control flow     - every jump and handler lands inside the proto on an
 *                       instruction boundary.
 * 3. Stack discipline - a dataflow pass proves that at every merge point the
 *                       operand stack depth agrees, that consumers have
 *                       enough operands, and that no reachable instruction
 *                       falls off the end of the proto.
 */

#define MAX_STACK_DEPTH 16384

typedef struct {
  const Image *im;
  char **err;
  int failed;
} Ver;

static void verr(Ver *v, const Proto *pr, int off, const char *fmt, ...) {
  if (v->failed) return;
  v->failed = 1;
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)n + 80);
  int line = 0;
  /* map offset to line */
  if (pr) {
    int lo = 0, hi = pr->nlines - 1, best = -1;
    while (lo <= hi) {
      int mid = (lo + hi) / 2;
      if (pr->line_off[mid] <= (uint32_t)off) { best = mid; lo = mid + 1; }
      else hi = mid - 1;
    }
    if (best >= 0) line = (int)pr->line_val[best];
  }
  char body[512];
  vsnprintf(body, sizeof body, fmt, ap2);
  va_end(ap2);
  snprintf(msg, (size_t)n + 80, "proto '%s' offset %d (line %d): %s",
           pr && pr->name ? pr->name : "?", off, line, body);
  *v->err = msg;
}

/* instruction size at pos, or -1 if malformed */
static int insn_size(const uint8_t *code, int len, int pos) {
  if (pos >= len) return -1;
  uint8_t op = code[pos];
  if (op >= OP_COUNT || op == OP_IR_LABEL || op == OP_IR_CAP) return -1;
  if (op == OP_MAKE_CLOSURE) {
    if (pos + 4 > len) return -1;
    int nc = code[pos + 3];
    int sz = 4 + nc * 3;
    if (pos + sz > len) return -1;
    return sz;
  }
  int os = op_operand_size((OpCode)op);
  if (os < 0) return -1;
  if (pos + 1 + os > len) return -1;
  return 1 + os;
}

static uint16_t get_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static int32_t get_i32(const uint8_t *p) {
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static int verify_proto(Ver *v, int pidx) {
  const Image *im = v->im;
  const Proto *pr = &im->protos[pidx];
  const uint8_t *code = pr->code;
  int len = pr->code_len;

  if (!code || len <= 0) { verr(v, pr, 0, "empty code"); return -1; }
  if (pr->arity > pr->max_locals) { verr(v, pr, 0, "arity exceeds max_locals"); return -1; }
  if (pr->n_upvals > 255) { verr(v, pr, 0, "too many upvalues"); return -1; }

  /* ---- structural pass + boundary map ---- */
  uint8_t *is_start = por_calloc((size_t)len + 1, 1);
  int pos = 0;
  while (pos < len) {
    int sz = insn_size(code, len, pos);
    if (sz < 0) {
      verr(v, pr, pos, "invalid or truncated instruction 0x%02x", code[pos]);
      free(is_start);
      return -1;
    }
    is_start[pos] = 1;
    uint8_t op = code[pos];
    const uint8_t *p = code + pos;

    switch (op) {
      case OP_PUSH_INT:
        if (get_u16(p + 1) >= im->n_consts || im->consts[get_u16(p + 1)].kind != C_INT) {
          verr(v, pr, pos, "push_int references bad constant");
          goto fail;
        }
        break;
      case OP_PUSH_FLOAT:
        if (get_u16(p + 1) >= im->n_consts || im->consts[get_u16(p + 1)].kind != C_NUM) {
          verr(v, pr, pos, "push_float references bad constant");
          goto fail;
        }
        break;
      case OP_PUSH_STR:
      case OP_PUSH_NATIVE:
        if (get_u16(p + 1) >= im->n_consts || im->consts[get_u16(p + 1)].kind != C_STR) {
          verr(v, pr, pos, "string operand references bad constant");
          goto fail;
        }
        break;
      case OP_FIELD_GET:
      case OP_FIELD_SET:
        if (get_u16(p + 1) >= im->n_consts || im->consts[get_u16(p + 1)].kind != C_STR) {
          verr(v, pr, pos, "field name references bad constant");
          goto fail;
        }
        break;
      case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
      case OP_LOAD_CELL: case OP_STORE_CELL:
        if (get_u16(p + 1) >= pr->max_locals) {
          verr(v, pr, pos, "slot %u exceeds max_locals %d", get_u16(p + 1), pr->max_locals);
          goto fail;
        }
        break;
      case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
        if (get_u16(p + 1) >= pr->n_upvals) {
          verr(v, pr, pos, "upvalue %u exceeds proto upvalue count %d",
               get_u16(p + 1), pr->n_upvals);
          goto fail;
        }
        break;
      case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: {
        uint16_t slot = get_u16(p + 1);
        int limit = 0;
        for (int i = 0; i < im->n_modules; i++) {
          int l = POR_N_PRELUDE + im->modules[i].n_globals;
          if (l > limit) limit = l;
        }
        if (limit < POR_N_PRELUDE) limit = 65535;
        if (slot >= limit) {
          verr(v, pr, pos, "global slot %u out of range", slot);
          goto fail;
        }
        break;
      }
      case OP_PUSH_MODULE:
        if (get_u16(p + 1) >= im->n_modules) {
          verr(v, pr, pos, "module index out of range");
          goto fail;
        }
        break;
      case OP_NEW_RECORD:
        if (get_u16(p + 1) >= im->n_records) {
          verr(v, pr, pos, "record index out of range");
          goto fail;
        }
        break;
      case OP_MAKE_CLOSURE: {
        uint16_t pidx2 = get_u16(p + 1);
        if (pidx2 >= im->n_protos) { verr(v, pr, pos, "closure proto out of range"); goto fail; }
        int nc = p[3];
        if (nc != im->protos[pidx2].n_upvals) {
          verr(v, pr, pos,
               "closure provides %d captures but proto '%s' expects %d",
               nc, im->protos[pidx2].name ? im->protos[pidx2].name : "?",
               im->protos[pidx2].n_upvals);
          goto fail;
        }
        for (int k = 0; k < nc; k++) {
          uint8_t src = p[4 + k * 3];
          uint16_t idx = get_u16(p + 5 + k * 3);
          if (src == 0) {
            if (idx >= pr->max_locals) { verr(v, pr, pos, "capture local %u out of range", idx); goto fail; }
          } else if (src == 1) {
            if (idx >= pr->n_upvals) { verr(v, pr, pos, "capture upval %u out of range", idx); goto fail; }
          } else { verr(v, pr, pos, "capture source %u invalid", src); goto fail; }
        }
        break;
      }
      default:
        break;
    }
    pos += sz;
    continue;
  fail:
    free(is_start);
    return -1;
  }
  if (pos != len) {
    verr(v, pr, pos, "code does not end on an instruction boundary");
    free(is_start);
    return -1;
  }

  /* ---- jump target validation (linear scan) ---- */
  pos = 0;
  while (pos < len) {
    int sz = insn_size(code, len, pos);
    uint8_t op = code[pos];
    if (op == OP_JMP || op == OP_JMP_IF_FALSE || op == OP_JMP_IF_TRUE ||
        op == OP_ITER_NEXT || op == OP_PUSH_TRY) {
      int32_t rel = get_i32(code + pos + 1);
      int64_t tgt = (int64_t)pos + sz + rel;
      if (tgt < 0 || tgt >= len || !is_start[tgt]) {
        verr(v, pr, pos, "jump target %lld is outside the proto or not an instruction boundary",
             (long long)tgt);
        free(is_start);
        return -1;
      }
    }
    pos += sz;
  }

  /* ---- stack dataflow ---- */
  int32_t *depth = por_alloc(sizeof(int32_t) * (size_t)(len + 1));
  for (int i = 0; i < len; i++) depth[i] = -1;
  int *work = por_alloc(sizeof(int) * (size_t)(len + 1));
  int wl = 0, maxd = 0;
  depth[0] = 0;
  work[wl++] = 0;

  while (wl > 0) {
    int ip = work[--wl];
    int d = depth[ip];
    int sz = insn_size(code, len, ip);
    uint8_t op = code[ip];
    const uint8_t *p = code + ip;
    int need = d, nd = d;
    const char *what = NULL;

    switch (op) {
      case OP_PUSH_NIL: case OP_PUSH_TRUE: case OP_PUSH_FALSE:
      case OP_PUSH_INT: case OP_PUSH_FLOAT: case OP_PUSH_STR:
      case OP_PUSH_MODULE: case OP_PUSH_NATIVE:
      case OP_LOAD_LOCAL: case OP_LOAD_CELL: case OP_LOAD_UPVAL:
      case OP_LOAD_GLOBAL: case OP_DUP: case OP_MAKE_CLOSURE:
        nd = d + 1; break;
      case OP_POP: case OP_STORE_LOCAL: case OP_STORE_CELL:
      case OP_STORE_UPVAL: case OP_STORE_GLOBAL:
        need = 1; nd = d - 1; break;
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
      case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
      case OP_INDEX_GET:
        need = 2; nd = d - 1; break;
      case OP_NEG: case OP_NOT: case OP_BOX: case OP_FIELD_GET:
      case OP_TONUM:
      case OP_ITER_NEW:
        need = 1; nd = d; break;
      case OP_POP_TRY:
        need = 0; nd = d; break; /* pops a handler mark, not a value */
      case OP_INDEX_SET:
        need = 3; nd = d - 3; break;
      case OP_FIELD_SET:
        need = 2; nd = d - 2; break;
      case OP_NEW_LIST: {
        int c = get_u16(p + 1);
        need = c; nd = d - c + 1; break;
      }
      case OP_NEW_MAP: {
        int c = get_u16(p + 1) * 2;
        need = c; nd = d - c + 1; break;
      }
      case OP_NEW_RECORD: {
        int c = im->records[get_u16(p + 1)].nfields;
        need = c; nd = d - c + 1; break;
      }
      case OP_CALL: {
        int argc = p[1];
        need = argc + 1; nd = d - argc; break;
      }
      case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
        need = 1; nd = d - 1; break;
      case OP_ITER_NEXT:
        need = 1; break; /* handled specially below */
      case OP_JMP:
        break;
      case OP_PUSH_TRY:
        break; /* handled specially below */
      case OP_RET: case OP_RAISE:
        need = (op == OP_RET) ? 1 : 1;
        break;
      default:
        what = "unexpected opcode in stack pass";
        break;
    }
    if (what) { verr(v, pr, ip, "%s", what); goto flow_fail; }
    if (d < need) {
      verr(v, pr, ip, "stack underflow: need %d value(s), have %d", need, d);
      goto flow_fail;
    }
    if (nd > MAX_STACK_DEPTH) {
      verr(v, pr, ip, "stack depth %d exceeds limit %d", nd, MAX_STACK_DEPTH);
      goto flow_fail;
    }
    if (nd > maxd) maxd = nd;

    /* successors */
    int succ[2];
    int nsucc = 0, sdepth[2];
    switch (op) {
      case OP_JMP: {
        int32_t rel = get_i32(p + 1);
        succ[0] = ip + sz + rel; sdepth[0] = d; nsucc = 1;
        break;
      }
      case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
        int32_t rel = get_i32(p + 1);
        succ[0] = ip + sz + rel; sdepth[0] = nd;
        succ[1] = ip + sz; sdepth[1] = nd; nsucc = 2;
        break;
      }
      case OP_ITER_NEXT: {
        int32_t rel = get_i32(p + 1);
        succ[0] = ip + sz + rel; sdepth[0] = d - 1; /* exhausted: iterator popped */
        succ[1] = ip + sz; sdepth[1] = d + 1;       /* yields a value */
        nsucc = 2;
        break;
      }
      case OP_PUSH_TRY: {
        int32_t rel = get_i32(p + 1);
        succ[0] = ip + sz + rel; sdepth[0] = d + 1; /* handler receives the error */
        succ[1] = ip + sz; sdepth[1] = d; nsucc = 2;
        break;
      }
      case OP_RET: case OP_RAISE:
        nsucc = 0; break;
      default: {
        if (ip + sz >= len) {
          verr(v, pr, ip, "reachable instruction falls off the end of the proto");
          goto flow_fail;
        }
        succ[0] = ip + sz; sdepth[0] = nd; nsucc = 1;
        break;
      }
    }
    for (int i = 0; i < nsucc; i++) {
      int t = succ[i];
      if (t < 0 || t >= len || !is_start[t]) {
        verr(v, pr, ip, "control transfer to invalid offset %d", t);
        goto flow_fail;
      }
      if (depth[t] == -1) {
        depth[t] = sdepth[i];
        work[wl++] = t;
      } else if (depth[t] != sdepth[i]) {
        verr(v, pr, t, "stack depth mismatch at merge: %d vs %d", depth[t], sdepth[i]);
        goto flow_fail;
      }
    }
  }

  free(work);
  free(depth);
  free(is_start);
  return 0;
flow_fail:
  free(work);
  free(depth);
  free(is_start);
  return -1;
}

int image_verify(const Image *im, char **err) {
  Ver v;
  v.im = im;
  v.err = err;
  v.failed = 0;
  *err = NULL;

  if (im->n_protos <= 0) { *err = por_strdup("image has no prototypes"); return -1; }
  if (im->n_modules <= 0) { *err = por_strdup("image has no modules"); return -1; }
  if (im->entry_module < 0 || im->entry_module >= im->n_modules) {
    *err = por_strdup("entry module out of range");
    return -1;
  }
  if (im->entry_proto < 0 || im->entry_proto >= im->n_protos) {
    *err = por_strdup("entry prototype out of range");
    return -1;
  }

  for (int i = 0; i < im->n_records; i++) {
    const RecordDef *r = &im->records[i];
    if (!r->name) { *err = por_strdup("record without a name"); return -1; }
    if (r->nfields < 0 || r->nfields > 255) {
      *err = por_strdup("record has an invalid field count");
      return -1;
    }
    for (int j = 0; j < r->nfields; j++)
      if (!r->field_names[j]) { *err = por_strdup("record field without a name"); return -1; }
  }

  for (int i = 0; i < im->n_modules; i++) {
    const ModuleDef *m = &im->modules[i];
    if (!m->name) { *err = por_strdup("module without a name"); return -1; }
    if (m->init_proto < 0 || m->init_proto >= im->n_protos) {
      *err = por_strdup("module init prototype out of range");
      return -1;
    }
    if (im->protos[m->init_proto].n_upvals != 0) {
      /* run_init always creates the init closure with zero cells */
      *err = por_strdup("module init prototype captures upvalues");
      return -1;
    }
    if (m->n_globals < 0 || POR_N_PRELUDE + m->n_globals > 65535) {
      *err = por_strdup("module global count out of range");
      return -1;
    }
    for (int j = 0; j < m->n_globals; j++)
      if (!m->global_names[j]) { *err = por_strdup("global without a name"); return -1; }
  }

  for (int i = 0; i < im->n_protos; i++) {
    const Proto *pr = &im->protos[i];
    if (!pr->name) { *err = por_strdup("prototype without a name"); return -1; }
    if (pr->nparams > 0 && !pr->param_names) {
      *err = por_strdup("prototype missing parameter names");
      return -1;
    }
    int last = -1;
    for (int j = 0; j < pr->nlines; j++) {
      if ((int)pr->line_off[j] > pr->code_len || (int)pr->line_off[j] < last) {
        *err = por_strdup("prototype line table is not sorted / out of range");
        return -1;
      }
      last = (int)pr->line_off[j];
    }
    if (verify_proto(&v, i) != 0) return -1;
  }
  return 0;
}
