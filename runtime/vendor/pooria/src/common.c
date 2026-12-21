#include "common.h"

void *por_alloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) { fprintf(stderr, "pooria: out of memory\n"); exit(70); }
  return p;
}
void *por_realloc(void *p, size_t n) {
  void *q = realloc(p, n ? n : 1);
  if (!q) { fprintf(stderr, "pooria: out of memory\n"); exit(70); }
  return q;
}
void *por_calloc(size_t n, size_t sz) {
  void *p = calloc(n ? n : 1, sz ? sz : 1);
  if (!p) { fprintf(stderr, "pooria: out of memory\n"); exit(70); }
  return p;
}
char *por_strdup(const char *s) {
  size_t n = strlen(s);
  char *p = por_alloc(n + 1);
  memcpy(p, s, n + 1);
  return p;
}
char *por_strndup(const char *s, size_t n) {
  char *p = por_alloc(n + 1);
  memcpy(p, s, n);
  p[n] = 0;
  return p;
}

void buf_init(Buf *b) { b->data = NULL; b->len = b->cap = 0; }
void buf_free(Buf *b) { free(b->data); buf_init(b); }
static void buf_grow(Buf *b, size_t need) {
  if (b->len + need + 1 <= b->cap) return;
  size_t cap = b->cap ? b->cap : 64;
  while (cap < b->len + need + 1) cap *= 2;
  b->data = por_realloc(b->data, cap);
  b->cap = cap;
}
void buf_putc(Buf *b, char c) { buf_grow(b, 1); b->data[b->len++] = c; b->data[b->len] = 0; }
void buf_puts(Buf *b, const char *s) { buf_write(b, s, strlen(s)); }
void buf_write(Buf *b, const char *s, size_t n) {
  buf_grow(b, n);
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = 0;
}
void buf_printf(Buf *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (n < 0) { va_end(ap2); return; }
  buf_grow(b, (size_t)n);
  vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  b->len += (size_t)n;
}
char *buf_take(Buf *b) {
  char *p = b->data ? b->data : por_strdup("");
  buf_init(b);
  return p;
}

void vec_init(Vec *v) { v->items = NULL; v->len = v->cap = 0; }
void vec_free(Vec *v) { free(v->items); vec_init(v); }
void vec_push(Vec *v, void *p) {
  if (v->len == v->cap) {
    v->cap = v->cap ? v->cap * 2 : 8;
    v->items = por_realloc(v->items, (size_t)v->cap * sizeof(void *));
  }
  v->items[v->len++] = p;
}
void *vec_pop(Vec *v) { return v->len ? v->items[--v->len] : NULL; }

void diags_init(DiagList *d) { d->items = NULL; d->len = d->cap = 0; }
void diags_free(DiagList *d) {
  for (int i = 0; i < d->len; i++) free(d->items[i].msg);
  free(d->items);
  diags_init(d);
}
void diags_add(DiagList *d, const char *file, int line, int col, const char *fmt, ...) {
  if (d->len == d->cap) {
    d->cap = d->cap ? d->cap * 2 : 8;
    d->items = por_realloc(d->items, (size_t)d->cap * sizeof(Diag));
  }
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)n + 1);
  vsnprintf(msg, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  d->items[d->len].file = file;
  d->items[d->len].line = line;
  d->items[d->len].col = col;
  d->items[d->len].msg = msg;
  d->len++;
}
int diags_print(DiagList *d, FILE *out) {
  for (int i = 0; i < d->len; i++)
    fprintf(out, "%s:%d:%d: error: %s\n",
            d->items[i].file ? d->items[i].file : "<input>",
            d->items[i].line, d->items[i].col, d->items[i].msg);
  return d->len;
}

/* ---- arena ------------------------------------------------------------ */
struct ArenaChunk {
  ArenaChunk *next;
  size_t used, cap;
  /* data follows */
};
#define ARENA_CHUNK (64 * 1024)

void arena_init(Arena *a) { a->head = NULL; }
void arena_free(Arena *a) {
  ArenaChunk *c = a->head;
  while (c) {
    ArenaChunk *n = c->next;
    free(c);
    c = n;
  }
  a->head = NULL;
}
void *arena_alloc(Arena *a, size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (!a->head || a->head->used + n > a->head->cap) {
    size_t cap = n > ARENA_CHUNK ? n : ARENA_CHUNK;
    ArenaChunk *c = por_alloc(sizeof(ArenaChunk) + cap);
    c->next = a->head;
    c->used = 0;
    c->cap = cap;
    a->head = c;
  }
  void *p = (char *)(a->head + 1) + a->head->used;
  a->head->used += n;
  memset(p, 0, n);
  return p;
}
char *arena_strndup(Arena *a, const char *s, size_t n) {
  char *p = arena_alloc(a, n + 1);
  memcpy(p, s, n);
  return p;
}
char *arena_strdup(Arena *a, const char *s) { return arena_strndup(a, s, strlen(s)); }

void *arena_grow(Arena *a, void *arr, int n, size_t elem) {
  void *q = arena_alloc(a, elem * (size_t)(n + 1));
  if (arr && n > 0) memcpy(q, arr, elem * (size_t)n);
  return q;
}

/* CRC-32 (IEEE 802.3), bit-reflected, poly 0xEDB88320. */
uint32_t por_crc32(const uint8_t *data, size_t n) {
  static uint32_t table[256];
  static int init = 0;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    init = 1;
  }
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}
