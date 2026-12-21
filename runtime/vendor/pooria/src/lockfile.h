#ifndef POR_LOCKFILE_H
#define POR_LOCKFILE_H
/* pooria.lock: deterministic record of exactly what an install resolved. */

#include <stddef.h>

typedef struct {
  char *name;
  char *version;     /* exact */
  char *resolved;    /* source repository URL */
  char *artifact;    /* release artifact URL (may be file:// in tests) */
  char *sha256;      /* lowercase hex */
  char **dep_names;  /* snapshot of the package's own dependencies */
  char **dep_ranges;
  int ndeps;
} LockPkg;

typedef struct {
  int lockfile_version; /* 1 */
  char *registry;       /* registry identity used for this resolution */
  LockPkg *pkgs;
  int npkgs;            /* sorted by name */
} Lockfile;

#define LOCKFILE_VERSION 1

void lockfile_init(Lockfile *lk);
void lockfile_free(Lockfile *lk);
int lockfile_load(const char *path, Lockfile *out, char *err, size_t errsz);
int lockfile_save(const Lockfile *lk, const char *path); /* sorted, pretty */
/* Find a pinned package (NULL if absent). */
const LockPkg *lockfile_get(const Lockfile *lk, const char *name);
/* Insert/replace an entry (takes ownership of strings; keeps sorted). */
void lockfile_set(Lockfile *lk, const char *name, const char *version,
                  const char *resolved, const char *artifact,
                  const char *sha256, char **dep_names, char **dep_ranges,
                  int ndeps);

#endif
