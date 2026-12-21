#ifndef POR_MANIFEST_H
#define POR_MANIFEST_H
/* Package manifest (pooria.json) parsing and validation. */

#include <stddef.h>

typedef struct {
  char *name;   /* dependency package name */
  char *range;  /* version range (see semver.h) */
} ManifestDep;

typedef struct {
  char *name;          /* required */
  char *version;       /* required, exact semver */
  char *description;   /* optional */
  char *license;       /* optional */
  char *repository;    /* optional; required by `por publish` */
  char *main;          /* optional entry module; default "src/main.pooria" */
  char *pooria;        /* optional compiler compat range; default ">=0.1.0" */
  char *registry;      /* optional project-level registry URL override */
  char **authors;   int nauthors;
  char **keywords;  int nkeywords;
  ManifestDep *deps; int ndeps;
} Manifest;

#define MANIFEST_DEFAULT_MAIN "src/main.pooria"
#define MANIFEST_DEFAULT_POORIA ">=0.1.0"

/* Parse + validate in one step. 0 on success; err gets a precise message. */
int manifest_parse(const char *text, size_t len, Manifest *out,
                   char *err, size_t errsz);
void manifest_free(Manifest *m);

int manifest_load(const char *path, Manifest *out, char *err, size_t errsz);
int manifest_save(const Manifest *m, const char *path); /* pretty JSON */

/* 1 when the package name is acceptable (lowercase, [a-z0-9._-], <=64). */
int pkg_name_valid(const char *name);

/* Validate a repository URL like https://github.com/OWNER/REPO (optional .git) */
int repo_url_parse(const char *url, char *owner, size_t owner_sz,
                   char *repo, size_t repo_sz); /* 0 on success */

#endif
