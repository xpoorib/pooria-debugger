#ifndef POR_REGISTRY_H
#define POR_REGISTRY_H
/* Registry client: index/metadata retrieval, search, artifact download
 * with SHA-256 verification, disk cache and offline mode.
 *
 * Registry layout (docs/registry.md):
 *   <base>/index.json
 *   <base>/packages/<name>/package.json
 *   <base>/packages/<name>/versions.json
 *
 * The base URL is configurable: --registry > $POORIA_REGISTRY >
 * project pooria.json "registry" > user config.json > default GitHub URL.
 * Local bases (file:// or a directory path) work with no network at all. */

#include <stddef.h>
#include <stdint.h>
#include "json.h"

#define REG_DEFAULT_URL "https://raw.githubusercontent.com/xpoorib/pooria-packages/main"

typedef struct {
  char *base;       /* resolved registry base */
  char *cache_dir;  /* metadata mirror (home/registry) */
  int offline;      /* never touch the network */
  int timeout_s;
  long max_bytes;
} Registry;

/* Resolve the effective base URL: cli > env > manifest > user config > default.
 * malloc'd; caller frees. manifest_registry may be NULL. */
char *reg_resolve_base(const char *cli_flag, const char *manifest_registry);

int reg_init(Registry *r, const char *base, char *err, size_t errsz);
void reg_free(Registry *r);

/* Fetch + parse a metadata document. The returned Json must be json_free'd.
 * Network failures fall back to the disk cache (with a warning on stderr);
 * offline mode only reads the cache. */
Json *reg_index(Registry *r, char *err, size_t errsz);
Json *reg_package_meta(Registry *r, const char *name, char *err, size_t errsz);
Json *reg_versions(Registry *r, const char *name, char *err, size_t errsz);

typedef struct {
  char *name;
  char *description;
  char *latest;
} RegHit;

int reg_search(Registry *r, const char *query, RegHit **hits, int *nhits,
               char *err, size_t errsz);
void reg_hits_free(RegHit *hits, int n);

/* One entry of versions.json (parsed). */
typedef struct {
  char *version;
  char *sha256;
  char *artifact_url;
  char *repository;   /* source repo (may be "") */
  char **dep_names;
  char **dep_ranges;
  int ndeps;
  char *pooria;       /* compat range (may be "") */
  int yanked;
} RegVersion;

typedef struct {
  RegVersion *items;
  int n;
} RegVersionList;

int reg_versions_parse(const Json *j, const char *expected_name,
                       RegVersionList *out, char *err, size_t errsz);
void reg_versions_free(RegVersionList *v);

/* Download + SHA-256 verify an artifact into dest_path. Rejects on checksum
 * mismatch/absence (never silently skips verification). */
int reg_download(Registry *r, const char *url, const char *sha256,
                 const char *dest_path, char *err, size_t errsz);

/* Schema validation used by `por validate` and CI (0 = valid). */
int reg_validate_index_text(const char *text, size_t len, char *err, size_t errsz);
int reg_validate_package_meta_text(const char *text, size_t len,
                                   const char *expected_name,
                                   char *err, size_t errsz);
int reg_validate_versions_text(const char *text, size_t len,
                               const char *expected_name,
                               char *err, size_t errsz);

/* User config (home/config.json): {"registry": "...", "timeout": 30,
 * "offline": false, "maxBytes": 67108864}. Missing file = defaults. */
typedef struct {
  char *registry;
  int timeout_s;
  int offline;
  long max_bytes;
} UserConfig;

int user_config_load(UserConfig *out); /* never fails; defaults on error */
void user_config_free(UserConfig *c);

#endif
