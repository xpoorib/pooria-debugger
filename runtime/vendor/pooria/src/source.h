#ifndef POR_SOURCE_H
#define POR_SOURCE_H
/* POORIA source reader: loads files (or strings) and tracks positions. */

#include "common.h"

typedef struct {
  const char *name; /* display name, e.g. file path or "<repl>" */
  char *text;       /* owned NUL-terminated UTF-8 text */
  size_t len;
} Source;

/* Read a file; returns NULL and prints nothing on failure (caller reports). */
Source *source_from_file(const char *path);
Source *source_from_string(const char *name, const char *text);
void source_free(Source *s);

/* Convert a byte offset to line/col (1-based). */
void source_locate(const Source *s, size_t off, int *line, int *col);

#endif
