#ifndef POR_FMT_H
#define POR_FMT_H
/* Canonical formatter for POORIA source (por fmt). */

#include <stddef.h>

#include "common.h" /* DiagList */

/* Format POORIA source text. Returns a malloc'd (por_alloc) string with a
 * trailing newline, or NULL if the source has syntax errors (reported into
 * `diags`) or cannot be represented (unsupported numeric values). The input
 * is never modified and no comment is ever dropped: every `#` comment in the
 * input appears in the output.
 *
 * The formatter is idempotent: formatting its own output yields the same
 * bytes, and re-parsing the output yields an equivalent AST. */
char *por_fmt(const char *src, size_t len, const char *filename,
              DiagList *diags);

/* CLI driver for `por fmt [--check] <file|dir>...`: formats each file in
 * place (or, with check=1, only reports files that would change).
 * Returns 0 = ok, 1 = check found changes, 2 = errors. */
int por_fmt_main(char **paths, int npaths, int check);

#endif
