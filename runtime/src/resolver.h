#ifndef POR_RESOLVER_H
#define POR_RESOLVER_H
/* Dependency graph resolution.
 *
 * - deterministic: names processed alphabetically, versions tried newest
 *   first, pinned (lockfile) versions tried before anything else;
 * - backtracking over version choices, bounded by a work cap;
 * - conflict detection: an error names the package, the competing ranges
 *   and who required them;
 * - cycle detection: dependency cycles are rejected (module *import* cycles
 *   are a separate concern handled by the compiler);
 * - every chosen version must satisfy the package's declared `pooria`
 *   compiler-compatibility range against the running POR_VERSION. */

#include <stddef.h>
#include "lockfile.h"
#include "registry.h"

typedef struct {
  int (*get_versions)(void *ud, const char *name, RegVersionList *out,
                      char *err, size_t errsz);
  void *ud;
  const Lockfile *pins; /* existing lock: preferred versions (may be NULL) */
} ResolveInput;

typedef struct {
  char *name;
  char *version;
  char *sha256;
  char *artifact;   /* artifact URL */
  char *repository; /* source repository */
  char **dep_names;
  char **dep_ranges;
  int ndeps;
} ResolveEntry;

typedef struct {
  ResolveEntry *items;
  int n; /* sorted by name */
} ResolveResult;

int resolve_run(const char *const *root_names, const char *const *root_ranges,
                int nroots, const ResolveInput *in,
                ResolveResult *out, char *err, size_t errsz);
void resolve_result_free(ResolveResult *r);

#endif
