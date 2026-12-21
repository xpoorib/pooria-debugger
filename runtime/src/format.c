#include "bc.h"

/* ---- .pbc reader ------------------------------------------------------ */

typedef struct {
  const uint8_t *p, *end;
  int bad;
  char msg[160];
} Rd;

static void rd_fail(Rd *r, const char *m) {
  if (!r->bad) {
    r->bad = 1;
    snprintf(r->msg, sizeof r->msg, "%s", m);
  }
}
static uint8_t rd_u8(Rd *r) {
  if (r->p + 1 > r->end) { rd_fail(r, "truncated bytecode file"); return 0; }
  return *r->p++;
}
static uint16_t rd_u16(Rd *r) {
  if (r->p + 2 > r->end) { rd_fail(r, "truncated bytecode file"); return 0; }
  uint16_t v = (uint16_t)(r->p[0] | (r->p[1] << 8));
  r->p += 2;
  return v;
}
static uint32_t rd_u32(Rd *r) {
  if (r->p + 4 > r->end) { rd_fail(r, "truncated bytecode file"); return 0; }
  uint32_t v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
               ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
  r->p += 4;
  return v;
}
static uint64_t rd_u64(Rd *r) {
  uint64_t lo = rd_u32(r), hi = rd_u32(r);
  return lo | (hi << 32);
}
static void rd_bytes(Rd *r, void *dst, size_t n) {
  if (r->p + n > r->end) { rd_fail(r, "truncated bytecode file"); return; }
  memcpy(dst, r->p, n);
  r->p += n;
}

/* ---- writer ----------------------------------------------------------- */

static void wr_u8(Buf *b, uint8_t v) { buf_putc(b, (char)v); }
static void wr_u16(Buf *b, uint16_t v) {
  buf_putc(b, (char)(v & 0xFF));
  buf_putc(b, (char)((v >> 8) & 0xFF));
}
static void wr_u32(Buf *b, uint32_t v) {
  buf_putc(b, (char)(v & 0xFF));
  buf_putc(b, (char)((v >> 8) & 0xFF));
  buf_putc(b, (char)((v >> 16) & 0xFF));
  buf_putc(b, (char)((v >> 24) & 0xFF));
}
static void wr_u64(Buf *b, uint64_t v) {
  wr_u32(b, (uint32_t)v);
  wr_u32(b, (uint32_t)(v >> 32));
}

uint8_t *pbc_serialize(const Image *im, size_t *out_len) {
  Buf p;
  buf_init(&p);

  wr_u32(&p, (uint32_t)im->n_consts);
  for (int i = 0; i < im->n_consts; i++) {
    const Const *c = &im->consts[i];
    wr_u8(&p, (uint8_t)c->kind);
    if (c->kind == C_INT) wr_u64(&p, (uint64_t)c->i);
    else if (c->kind == C_NUM) {
      uint64_t bits;
      memcpy(&bits, &c->n, 8);
      wr_u64(&p, bits);
    } else {
      wr_u32(&p, (uint32_t)c->slen);
      buf_write(&p, c->s, (size_t)c->slen);
      wr_u8(&p, 0); /* NUL terminator for C consumers */
    }
  }

  wr_u32(&p, (uint32_t)im->n_records);
  for (int i = 0; i < im->n_records; i++) {
    const RecordDef *r = &im->records[i];
    /* name as a string entry inline */
    wr_u32(&p, (uint32_t)strlen(r->name));
    buf_write(&p, r->name, strlen(r->name));
    wr_u8(&p, 0);
    wr_u8(&p, (uint8_t)r->nfields);
    for (int j = 0; j < r->nfields; j++) {
      wr_u32(&p, (uint32_t)r->field_len[j]);
      buf_write(&p, r->field_names[j], (size_t)r->field_len[j]);
      wr_u8(&p, 0);
    }
  }

  wr_u32(&p, (uint32_t)im->n_protos);
  for (int i = 0; i < im->n_protos; i++) {
    const Proto *pr = &im->protos[i];
    wr_u32(&p, (uint32_t)strlen(pr->name));
    buf_write(&p, pr->name, strlen(pr->name));
    wr_u8(&p, 0);
    wr_u8(&p, (uint8_t)pr->arity);
    wr_u8(&p, (uint8_t)pr->n_upvals);
    wr_u16(&p, (uint16_t)pr->max_locals);
    wr_u32(&p, (uint32_t)pr->code_len);
    buf_write(&p, (const char *)pr->code, (size_t)pr->code_len);
    wr_u32(&p, (uint32_t)pr->nlines);
    for (int j = 0; j < pr->nlines; j++) {
      wr_u32(&p, pr->line_off[j]);
      wr_u32(&p, pr->line_val[j]);
    }
    wr_u8(&p, (uint8_t)pr->nparams);
    for (int j = 0; j < pr->nparams; j++) {
      const char *nm = pr->param_names ? pr->param_names[j] : "?";
      wr_u32(&p, (uint32_t)strlen(nm));
      buf_write(&p, nm, strlen(nm));
      wr_u8(&p, 0);
    }
  }

  wr_u32(&p, (uint32_t)im->n_modules);
  for (int i = 0; i < im->n_modules; i++) {
    const ModuleDef *m = &im->modules[i];
    wr_u32(&p, (uint32_t)strlen(m->name));
    buf_write(&p, m->name, strlen(m->name));
    wr_u8(&p, 0);
    wr_u16(&p, (uint16_t)m->init_proto);
    wr_u16(&p, (uint16_t)m->n_globals);
    for (int j = 0; j < m->n_globals; j++) {
      const char *gn = m->global_names[j];
      wr_u32(&p, (uint32_t)strlen(gn));
      buf_write(&p, gn, strlen(gn));
      wr_u8(&p, 0);
    }
  }
  wr_u16(&p, (uint16_t)im->entry_module);
  wr_u16(&p, (uint16_t)im->entry_proto);

  /* header: magic | version | flags | payload_len | crc | payload */
  size_t total = 4 + 2 + 2 + 4 + 4 + p.len;
  uint8_t *out = por_alloc(total);
  memcpy(out, POR_PBC_MAGIC, 4);
  out[4] = (uint8_t)(POR_PBC_VERSION & 0xFF);
  out[5] = (uint8_t)(POR_PBC_VERSION >> 8);
  out[6] = out[7] = 0;
  uint32_t plen = (uint32_t)p.len;
  out[8] = (uint8_t)(plen & 0xFF);
  out[9] = (uint8_t)((plen >> 8) & 0xFF);
  out[10] = (uint8_t)((plen >> 16) & 0xFF);
  out[11] = (uint8_t)((plen >> 24) & 0xFF);
  uint32_t crc = por_crc32((const uint8_t *)p.data, p.len);
  out[12] = (uint8_t)(crc & 0xFF);
  out[13] = (uint8_t)((crc >> 8) & 0xFF);
  out[14] = (uint8_t)((crc >> 16) & 0xFF);
  out[15] = (uint8_t)((crc >> 24) & 0xFF);
  memcpy(out + 16, p.data, p.len);
  buf_free(&p);
  *out_len = total;
  return out;
}

static char *rd_str(Rd *r) {
  uint32_t n = rd_u32(r);
  if (r->bad) return NULL;
  if (r->p + n + 1 > r->end) { rd_fail(r, "truncated string"); return NULL; }
  char *s = por_strndup((const char *)r->p, n);
  r->p += n;
  if (rd_u8(r) != 0) rd_fail(r, "string missing terminator");
  return s;
}

Image *pbc_load(const uint8_t *data, size_t len, char **err) {
  *err = NULL;
  if (len < 16) { *err = por_strdup("file too small to be POORIA bytecode"); return NULL; }
  if (memcmp(data, POR_PBC_MAGIC, 4) != 0) {
    *err = por_strdup("not a POORIA bytecode file (bad magic)");
    return NULL;
  }
  uint16_t ver = (uint16_t)(data[4] | (data[5] << 8));
  if (ver != POR_PBC_VERSION) {
    Buf b; buf_init(&b);
    buf_printf(&b, "unsupported bytecode version %d (this build reads %d)",
               ver, POR_PBC_VERSION);
    *err = buf_take(&b);
    return NULL;
  }
  uint32_t plen = (uint32_t)data[8] | ((uint32_t)data[9] << 8) |
                  ((uint32_t)data[10] << 16) | ((uint32_t)data[11] << 24);
  if ((size_t)plen + 16 != len) { *err = por_strdup("bytecode length field mismatch"); return NULL; }
  uint32_t crc = (uint32_t)data[12] | ((uint32_t)data[13] << 8) |
                 ((uint32_t)data[14] << 16) | ((uint32_t)data[15] << 24);
  uint32_t got = por_crc32(data + 16, plen);
  if (crc != got) { *err = por_strdup("bytecode checksum mismatch (corrupt file)"); return NULL; }

  Rd r;
  r.p = data + 16;
  r.end = data + 16 + plen;
  r.bad = 0;
  r.msg[0] = 0;

  Image *im = por_calloc(1, sizeof(Image));
  image_init(im);

  uint32_t n = rd_u32(&r);
  if (n > 1000000) { rd_fail(&r, "unreasonable constant count"); n = 0; }
  im->n_consts = (int)n;
  im->consts = por_calloc(n ? n : 1, sizeof(Const));
  for (uint32_t i = 0; i < n && !r.bad; i++) {
    uint8_t k = rd_u8(&r);
    im->consts[i].kind = (ConstKind)k;
    if (k == C_INT) im->consts[i].i = (int64_t)rd_u64(&r);
    else if (k == C_NUM) {
      uint64_t bits = rd_u64(&r);
      memcpy(&im->consts[i].n, &bits, 8);
    } else if (k == C_STR) {
      im->consts[i].s = rd_str(&r);
      if (im->consts[i].s) im->consts[i].slen = (int)strlen(im->consts[i].s);
    } else rd_fail(&r, "unknown constant kind");
  }

  n = rd_u32(&r);
  if (n > 100000) { rd_fail(&r, "unreasonable record count"); n = 0; }
  im->n_records = (int)n;
  im->records = por_calloc(n ? n : 1, sizeof(RecordDef));
  for (uint32_t i = 0; i < n && !r.bad; i++) {
    RecordDef *rec = &im->records[i];
    rec->name = rd_str(&r); vec_push(&im->owned, rec->name);
    uint8_t nf = rd_u8(&r);
    rec->nfields = nf;
    rec->field_names = por_calloc(nf ? nf : 1, sizeof(char *));
    rec->field_len = por_calloc(nf ? nf : 1, sizeof(int));
    rec->field_types = NULL; /* runtime does not need them */
    for (int j = 0; j < nf && !r.bad; j++) {
      rec->field_names[j] = rd_str(&r); vec_push(&im->owned, rec->field_names[j]);
      rec->field_len[j] = rec->field_names[j] ? (int)strlen(rec->field_names[j]) : 0;
    }
    rec->global_idx = (int)i;
  }

  n = rd_u32(&r);
  if (n > 1000000) { rd_fail(&r, "unreasonable proto count"); n = 0; }
  im->n_protos = (int)n;
  im->protos = por_calloc(n ? n : 1, sizeof(Proto));
  for (uint32_t i = 0; i < n && !r.bad; i++) {
    Proto *pr = &im->protos[i];
    pr->name = rd_str(&r); vec_push(&im->owned, pr->name);
    pr->arity = rd_u8(&r);
    pr->n_upvals = rd_u8(&r);
    pr->max_locals = rd_u16(&r);
    uint32_t cl = rd_u32(&r);
    if (cl > 16 * 1024 * 1024) { rd_fail(&r, "proto code too large"); break; }
    pr->code_len = (int)cl;
    pr->code = por_alloc(cl ? cl : 1);
    rd_bytes(&r, pr->code, cl);
    uint32_t nl = rd_u32(&r);
    if (nl > 4 * 1024 * 1024) { rd_fail(&r, "line table too large"); break; }
    pr->nlines = (int)nl;
    pr->line_off = por_alloc(sizeof(uint32_t) * (nl ? nl : 1));
    pr->line_val = por_alloc(sizeof(uint32_t) * (nl ? nl : 1));
    for (uint32_t j = 0; j < nl && !r.bad; j++) {
      pr->line_off[j] = rd_u32(&r);
      pr->line_val[j] = rd_u32(&r);
    }
    uint8_t np = rd_u8(&r);
    pr->nparams = np;
    pr->param_names = por_calloc(np ? np : 1, sizeof(char *));
    for (int j = 0; j < np && !r.bad; j++) {
      pr->param_names[j] = rd_str(&r);
      vec_push(&im->owned, pr->param_names[j]);
    }
  }

  n = rd_u32(&r);
  if (n > 100000) { rd_fail(&r, "unreasonable module count"); n = 0; }
  im->n_modules = (int)n;
  im->modules = por_calloc(n ? n : 1, sizeof(ModuleDef));
  for (uint32_t i = 0; i < n && !r.bad; i++) {
    ModuleDef *m = &im->modules[i];
    m->name = rd_str(&r); vec_push(&im->owned, m->name);
    m->init_proto = rd_u16(&r);
    uint16_t ng = rd_u16(&r);
    m->n_globals = ng;
    m->global_names = por_calloc(ng ? ng : 1, sizeof(char *));
    for (int j = 0; j < ng && !r.bad; j++) {
      m->global_names[j] = rd_str(&r);
      vec_push(&im->owned, m->global_names[j]);
    }
  }
  im->entry_module = rd_u16(&r);
  im->entry_proto = rd_u16(&r);

  if (!r.bad && r.p != r.end) rd_fail(&r, "trailing bytes after bytecode payload");
  if (r.bad) {
    *err = por_strdup(r.msg);
    image_free(im);
    free(im);
    return NULL;
  }
  if (image_verify(im, err) != 0) {
    image_free(im);
    free(im);
    return NULL;
  }
  return im;
}
