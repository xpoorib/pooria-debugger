#ifndef POR_STDLIB_GEN_H
#define POR_STDLIB_GEN_H
/* Embedded POORIA standard library sources (generated). */

typedef struct {
  const char *name; /* module name, e.g. "math" */
  const char *src;  /* POORIA source text */
} PorStdlibEntry;

extern const PorStdlibEntry por_stdlib_sources[];

#endif
