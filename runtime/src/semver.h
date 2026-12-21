#ifndef POR_SEMVER_H
#define POR_SEMVER_H
/* Semantic versions (MAJOR.MINOR.PATCH[-prerelease]) and range matching.
 *
 * Supported range syntax (documented in docs/package-manager.md):
 *   * / (empty)        any release (prereleases excluded)
 *   1.2.3              exact
 *   =1.2.3             exact
 *   ^1.2.3             compatible: >=1.2.3 <2.0.0 (0.x: <0.3.0 / <0.0.4)
 *   ~1.2.3             approximately: >=1.2.3 <1.3.0
 *   >= > <= <          comparisons
 *   1.2 / 1            partial versions: >=1.2.0 <1.3.0 / >=1.0.0 <2.0.0
 *   space/comma        AND within a clause
 *   ||                 OR between clauses
 * Prerelease versions satisfy a range only when a comparator names a
 * prerelease with the same X.Y.Z base (or the version equals it).
 */

#include <stddef.h>

typedef struct {
  int major, minor, patch;
  char pre[64]; /* "" when absent; otherwise the prerelease identifier */
} SemVer;

int semver_parse(const char *s, SemVer *out);      /* 0 on success */
int semver_cmp(const SemVer *a, const SemVer *b);  /* -1/0/1 */
int ver_range_match(const char *range, const char *version); /* 1 = matches */
/* Syntax-check a range; 0 = valid, -1 = invalid (message in err). */
int ver_range_valid(const char *range, char *err, size_t errsz);

#endif
