#ifndef POR_COMMON_H
#define POR_COMMON_H
/* POORIA common definitions: memory, buffers, diagnostics. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

#define POR_VERSION "0.1.0"

/* ---- fatal OOM-safe allocation -------------------------------------- */
void *por_alloc(size_t n);
void *por_realloc(void *p, size_t n);
void *por_calloc(size_t n, size_t sz);
char *por_strdup(const char *s);
char *por_strndup(const char *s, size_t n);

/* ---- dynamic byte/string buffer -------------------------------------- */
typedef struct {
  char *data;
  size_t len, cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_putc(Buf *b, char c);
void buf_puts(Buf *b, const char *s);
void buf_write(Buf *b, const char *s, size_t n);
void buf_printf(Buf *b, const char *fmt, ...);
char *buf_take(Buf *b); /* transfer ownership, reset buffer */

/* ---- dynamic array of void* ------------------------------------------ */
typedef struct {
  void **items;
  int len, cap;
} Vec;

void vec_init(Vec *v);
void vec_free(Vec *v);           /* frees the vector, not elements */
void vec_push(Vec *v, void *p);
void *vec_pop(Vec *v);

/* ---- diagnostics ------------------------------------------------------ */
/* A compile error carries a source position and message. */
typedef struct {
  const char *file; /* borrowed */
  int line, col;
  char *msg;
} Diag;

typedef struct {
  Diag *items;
  int len, cap;
} DiagList;

void diags_init(DiagList *d);
void diags_free(DiagList *d);
void diags_add(DiagList *d, const char *file, int line, int col, const char *fmt, ...);
int diags_print(DiagList *d, FILE *out); /* returns count */

/* CRC32 (IEEE) used by the bytecode file format. */
uint32_t por_crc32(const uint8_t *data, size_t n);

/* Prelude global slot count (fixed native bindings in every module). */
#define POR_N_PRELUDE 8

/* ---- arena: bump allocator for compiler data (AST, types, strings) ---- */
typedef struct ArenaChunk ArenaChunk;
typedef struct {
  ArenaChunk *head;
} Arena;

void arena_init(Arena *a);
void arena_free(Arena *a);            /* frees everything allocated from it */
void *arena_alloc(Arena *a, size_t n); /* zeroed */
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_strdup(Arena *a, const char *s);
void *arena_grow(Arena *a, void *arr, int n, size_t elem); /* arr of n elems -> n+1 */

#endif
