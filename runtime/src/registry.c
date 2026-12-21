#include "registry.h"
#include "common.h"
#include "fs.h"
#include "http.h"
#include "semver.h"
#include "sha256.h"
#include "manifest.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>

/* ---- configuration ----------------------------------------------------- */

static char *rstrip_slash(const char *s) {
  char *out = por_strdup(s);
  size_t n = strlen(out);
  while (n > 1 && out[n - 1] == '/') out[--n] = 0;
  return out;
}

int user_config_load(UserConfig *out) {
  memset(out, 0, sizeof *out);
  out->timeout_s = HTTP_DEFAULT_TIMEOUT;
  out->max_bytes = HTTP_DEFAULT_MAX_BYTES;
  char *home = fs_pooria_home();
  char *path = fs_join(home, "config.json");
  free(home);
  size_t len = 0;
  char *text = fs_read_file(path, &len);
  free(path);
  if (!text) return 0; /* missing config is fine */
  char jerr[128];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  free(text);
  if (!j) {
    fprintf(stderr, "pooria: warning: config.json ignored: %s\n", jerr);
    return 0;
  }
  if (j->kind == JSON_OBJ) {
    const char *reg = json_get_str(j, "registry", NULL);
    if (reg && *reg) out->registry = por_strdup(reg);
    double t = json_get_num(j, "timeout", -1);
    if (t > 0 && t <= 600) out->timeout_s = (int)t;
    double m = json_get_num(j, "maxBytes", -1);
    if (m > 0 && m <= (double)LONG_MAX) out->max_bytes = (long)m;
    out->offline = json_get_bool(j, "offline", 0);
  }
  json_free(j);
  return 0;
}

void user_config_free(UserConfig *c) {
  free(c->registry);
  c->registry = NULL;
}

char *reg_resolve_base(const char *cli_flag, const char *manifest_registry) {
  if (cli_flag && *cli_flag) return rstrip_slash(cli_flag);
  const char *env = getenv("POORIA_REGISTRY");
  if (env && *env) return rstrip_slash(env);
  if (manifest_registry && *manifest_registry)
    return rstrip_slash(manifest_registry);
  UserConfig cfg;
  user_config_load(&cfg);
  char *base = NULL;
  if (cfg.registry && *cfg.registry) base = rstrip_slash(cfg.registry);
  user_config_free(&cfg);
  if (base) return base;
  return por_strdup(REG_DEFAULT_URL);
}

int reg_init(Registry *r, const char *base, char *err, size_t errsz) {
  memset(r, 0, sizeof *r);
  if (!base || !*base) {
    if (err && errsz) snprintf(err, errsz, "empty registry URL");
    return -1;
  }
  r->base = rstrip_slash(base);
  char *home = fs_pooria_home();
  r->cache_dir = fs_join(home, "registry");
  free(home);
  UserConfig cfg;
  user_config_load(&cfg);
  r->timeout_s = cfg.timeout_s;
  r->max_bytes = cfg.max_bytes;
  r->offline = cfg.offline;
  user_config_free(&cfg);
  const char *off = getenv("POORIA_OFFLINE");
  if (off && (*off == '1' || strcmp(off, "true") == 0 || strcmp(off, "yes") == 0))
    r->offline = 1;
  return 0;
}

void reg_free(Registry *r) {
  free(r->base);
  free(r->cache_dir);
  memset(r, 0, sizeof *r);
}

static void http_opts_of(const Registry *r, HttpOpts *o) {
  o->timeout_s = r->timeout_s;
  o->max_bytes = r->max_bytes;
}

/* ---- document fetching ------------------------------------------------- */

static Json *reg_fetch_doc(Registry *r, const char *rel, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  char *url = fs_join(r->base, rel);
  char *cache = fs_join(r->cache_dir, rel);
  char ferr[300];
  Json *j = NULL;

  if (http_is_local(r->base)) {
    size_t len = 0;
    char *text = fs_read_file(http_local_path(url), &len);
    if (!text) {
      if (err && errsz) snprintf(err, errsz, "registry file not found: %s", url);
      goto out;
    }
    j = json_parse(text, len, ferr, sizeof ferr);
    free(text);
    if (!j && err && errsz)
      snprintf(err, errsz, "%s: invalid JSON: %s", url, ferr);
    goto out;
  }

  if (r->offline) {
    size_t len = 0;
    char *text = fs_read_file(cache, &len);
    if (!text) {
      if (err && errsz)
        snprintf(err, errsz,
                 "offline: '%s' is not cached (run once online first)", rel);
      goto out;
    }
    j = json_parse(text, len, ferr, sizeof ferr);
    free(text);
    if (!j && err && errsz)
      snprintf(err, errsz, "cached %s: invalid JSON: %s", rel, ferr);
    goto out;
  }

  HttpOpts opts;
  http_opts_of(r, &opts);
  if (http_fetch(url, cache, &opts, ferr, sizeof ferr) != 0) {
    /* fall back to a cached copy if we have one */
    size_t len = 0;
    char *text = fs_read_file(cache, &len);
    if (!text) {
      if (err && errsz) snprintf(err, errsz, "%s", ferr);
      goto out;
    }
    fprintf(stderr, "pooria: warning: %s (%s); using cached copy\n", ferr, rel);
    j = json_parse(text, len, ferr, sizeof ferr);
    free(text);
    if (!j && err && errsz)
      snprintf(err, errsz, "cached %s: invalid JSON: %s", rel, ferr);
    goto out;
  }

  size_t len = 0;
  char *text = fs_read_file(cache, &len);
  if (!text) {
    if (err && errsz) snprintf(err, errsz, "cannot read '%s'", cache);
    goto out;
  }
  j = json_parse(text, len, ferr, sizeof ferr);
  free(text);
  if (!j && err && errsz)
    snprintf(err, errsz, "%s: invalid JSON: %s", rel, ferr);
out:
  free(url);
  free(cache);
  return j;
}

Json *reg_index(Registry *r, char *err, size_t errsz) {
  return reg_fetch_doc(r, "index.json", err, errsz);
}

static int name_path_ok(const char *name, char *err, size_t errsz) {
  if (!pkg_name_valid(name)) {
    if (err && errsz) snprintf(err, errsz, "invalid package name '%s'", name);
    return -1;
  }
  return 0;
}

Json *reg_package_meta(Registry *r, const char *name, char *err, size_t errsz) {
  if (name_path_ok(name, err, errsz) != 0) return NULL;
  char rel[160];
  snprintf(rel, sizeof rel, "packages/%s/package.json", name);
  return reg_fetch_doc(r, rel, err, errsz);
}

Json *reg_versions(Registry *r, const char *name, char *err, size_t errsz) {
  if (name_path_ok(name, err, errsz) != 0) return NULL;
  char rel[160];
  snprintf(rel, sizeof rel, "packages/%s/versions.json", name);
  return reg_fetch_doc(r, rel, err, errsz);
}

/* ---- versions.json ----------------------------------------------------- */

static int is_sha256_hex(const char *s) {
  if (!s || strlen(s) != 64) return 0;
  for (int i = 0; i < 64; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
  }
  return 1;
}

static int str_contains_ci(const char *hay, const char *needle) {
  if (!hay || !needle || !*needle) return 0;
  size_t nl = strlen(needle);
  for (const char *p = hay; *p; p++) {
    size_t i = 0;
    while (i < nl && p[i] &&
           tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
      i++;
    if (i == nl) return 1;
  }
  return 0;
}

static int regver_cmp_desc(const void *a, const void *b) {
  const RegVersion *x = a, *y = b;
  SemVer vx, vy;
  if (semver_parse(x->version, &vx) != 0) return 1;
  if (semver_parse(y->version, &vy) != 0) return -1;
  return semver_cmp(&vy, &vx); /* descending */
}

int reg_versions_parse(const Json *j, const char *expected_name,
                       RegVersionList *out, char *err, size_t errsz) {
  memset(out, 0, sizeof *out);
  if (!j || j->kind != JSON_OBJ) {
    if (err && errsz) snprintf(err, errsz, "versions document must be an object");
    return -1;
  }
  const char *name = json_get_str(j, "name", NULL);
  if (!name || !*name) {
    if (err && errsz) snprintf(err, errsz, "versions document needs 'name'");
    return -1;
  }
  if (expected_name && strcmp(name, expected_name) != 0) {
    if (err && errsz)
      snprintf(err, errsz, "versions document name '%s' != expected '%s'",
               name, expected_name);
    return -1;
  }
  Json *arr = json_obj_get(j, "versions");
  if (!arr || arr->kind != JSON_ARR) {
    if (err && errsz) snprintf(err, errsz, "'versions' must be an array");
    return -1;
  }
  out->items = por_calloc(arr->u.arr.len ? (size_t)arr->u.arr.len : 1,
                          sizeof(RegVersion));
  for (int i = 0; i < arr->u.arr.len; i++) {
    Json *e = arr->u.arr.items[i];
    RegVersion *v = &out->items[out->n];
    if (!e || e->kind != JSON_OBJ) {
      if (err && errsz) snprintf(err, errsz, "versions[%d] must be an object", i);
      goto fail;
    }
    const char *ver = json_get_str(e, "version", NULL);
    const char *sha = json_get_str(e, "sha256", NULL);
    const char *url = json_get_str(e, "url", NULL);
    SemVer sv;
    if (!ver || semver_parse(ver, &sv) != 0) {
      if (err && errsz) snprintf(err, errsz, "versions[%d]: invalid semver", i);
      goto fail;
    }
    if (!is_sha256_hex(sha)) {
      if (err && errsz)
        snprintf(err, errsz, "versions[%d] ('%s'): sha256 must be 64 lowercase hex chars",
                 i, ver);
      goto fail;
    }
    if (!url || !*url) {
      if (err && errsz) snprintf(err, errsz, "versions[%d]: missing artifact 'url'", i);
      goto fail;
    }
    const char *repo = json_get_str(e, "repository", "");
    const char *pooria = json_get_str(e, "pooria", "");
    if (*pooria && ver_range_valid(pooria, NULL, 0) != 0) {
      if (err && errsz) snprintf(err, errsz, "versions[%d]: bad 'pooria' range", i);
      goto fail;
    }
    v->version = por_strdup(ver);
    v->sha256 = por_strdup(sha);
    v->artifact_url = por_strdup(url);
    v->repository = por_strdup(repo ? repo : "");
    v->pooria = por_strdup(pooria ? pooria : "");
    v->yanked = json_get_bool(e, "yanked", 0);
    Json *deps = json_obj_get(e, "dependencies");
    if (deps) {
      if (deps->kind != JSON_OBJ) {
        if (err && errsz) snprintf(err, errsz, "versions[%d]: dependencies must be an object", i);
        goto fail;
      }
      v->ndeps = deps->u.obj.len;
      v->dep_names = por_calloc(deps->u.obj.len ? (size_t)deps->u.obj.len : 1,
                                sizeof(char *));
      v->dep_ranges = por_calloc(deps->u.obj.len ? (size_t)deps->u.obj.len : 1,
                                 sizeof(char *));
      for (int k = 0; k < deps->u.obj.len; k++) {
        Json *dv = deps->u.obj.vals[k];
        if (!pkg_name_valid(deps->u.obj.keys[k]) || !dv || dv->kind != JSON_STR ||
            ver_range_valid(dv->u.str, NULL, 0) != 0) {
          if (err && errsz)
            snprintf(err, errsz, "versions[%d]: bad dependency '%s'",
                     i, deps->u.obj.keys[k]);
          goto fail;
        }
        v->dep_names[k] = por_strdup(deps->u.obj.keys[k]);
        v->dep_ranges[k] = por_strdup(dv->u.str);
      }
    }
    out->n++;
  }
  qsort(out->items, (size_t)out->n, sizeof(RegVersion), regver_cmp_desc);
  return 0;
fail:
  reg_versions_free(out);
  return -1;
}

void reg_versions_free(RegVersionList *v) {
  for (int i = 0; i < v->n; i++) {
    RegVersion *e = &v->items[i];
    free(e->version);
    free(e->sha256);
    free(e->artifact_url);
    free(e->repository);
    free(e->pooria);
    for (int k = 0; k < e->ndeps; k++) {
      free(e->dep_names[k]);
      free(e->dep_ranges[k]);
    }
    free(e->dep_names);
    free(e->dep_ranges);
  }
  free(v->items);
  memset(v, 0, sizeof *v);
}

/* ---- search ------------------------------------------------------------- */

int reg_search(Registry *r, const char *query, RegHit **hits, int *nhits,
               char *err, size_t errsz) {
  *hits = NULL;
  *nhits = 0;
  Json *idx = reg_index(r, err, errsz);
  if (!idx) return -1;
  int rc = -1;
  Json *arr = json_obj_get(idx, "packages");
  if (!arr || arr->kind != JSON_ARR) {
    if (err && errsz) snprintf(err, errsz, "index.json: 'packages' must be an array");
    goto done;
  }
  RegHit *acc = por_calloc(arr->u.arr.len ? (size_t)arr->u.arr.len : 1, sizeof(RegHit));
  int n = 0;
  for (int i = 0; i < arr->u.arr.len; i++) {
    Json *e = arr->u.arr.items[i];
    if (!e || e->kind != JSON_OBJ) continue;
    const char *name = json_get_str(e, "name", NULL);
    const char *desc = json_get_str(e, "description", "");
    const char *latest = json_get_str(e, "latest", "");
    if (!name) continue;
    int hit = str_contains_ci(name, query);
    if (!hit) {
      Json *kw = json_obj_get(e, "keywords");
      if (kw && kw->kind == JSON_ARR)
        for (int k = 0; k < kw->u.arr.len && !hit; k++) {
          Json *w = kw->u.arr.items[k];
          if (w && w->kind == JSON_STR && str_contains_ci(w->u.str, query))
            hit = 1;
        }
      if (!hit && desc) hit = str_contains_ci(desc, query);
    }
    if (!hit) continue;
    acc[n].name = por_strdup(name);
    acc[n].description = por_strdup(desc ? desc : "");
    acc[n].latest = por_strdup(latest ? latest : "");
    n++;
  }
  *hits = acc;
  *nhits = n;
  rc = 0;
done:
  json_free(idx);
  return rc;
}

void reg_hits_free(RegHit *hits, int n) {
  for (int i = 0; i < n; i++) {
    free(hits[i].name);
    free(hits[i].description);
    free(hits[i].latest);
  }
  free(hits);
}

/* ---- artifact download + verification ---------------------------------- */

int reg_download(Registry *r, const char *url, const char *sha256,
                 const char *dest_path, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (!sha256 || !is_sha256_hex(sha256)) {
    if (err && errsz)
      snprintf(err, errsz, "refusing download: missing/invalid sha256 in metadata");
    return -1;
  }
  /* cache hit: existing artifact already verifies */
  if (fs_is_file(dest_path)) {
    char got[65];
    if (sha256_file(dest_path, got) == 0 && strcmp(got, sha256) == 0) return 0;
    fs_remove_file(dest_path); /* stale or corrupt */
  }
  HttpOpts opts;
  http_opts_of(r, &opts);
  char ferr[300];
  if (http_fetch(url, dest_path, &opts, ferr, sizeof ferr) != 0) {
    if (err && errsz) snprintf(err, errsz, "download failed: %s", ferr);
    return -1;
  }
  char got[65];
  if (sha256_file(dest_path, got) != 0) {
    if (err && errsz) snprintf(err, errsz, "cannot hash '%s'", dest_path);
    fs_remove_file(dest_path);
    return -1;
  }
  if (strcmp(got, sha256) != 0) {
    if (err && errsz)
      snprintf(err, errsz,
               "checksum mismatch for %s\n  expected sha256 %s\n  actual   sha256 %s"
               "\n  artifact rejected",
               url, sha256, got);
    fs_remove_file(dest_path);
    return -1;
  }
  return 0;
}

/* ---- schema validation -------------------------------------------------- */

int reg_validate_index_text(const char *text, size_t len,
                            char *err, size_t errsz) {
  char jerr[160];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  if (!j) {
    if (err && errsz) snprintf(err, errsz, "index.json: %s", jerr);
    return -1;
  }
  int rc = -1;
  if (j->kind != JSON_OBJ) {
    if (err && errsz) snprintf(err, errsz, "index.json: must be an object");
    goto done;
  }
  if ((int)json_get_num(j, "registryVersion", -1) != 1) {
    if (err && errsz) snprintf(err, errsz, "index.json: registryVersion must be 1");
    goto done;
  }
  Json *arr = json_obj_get(j, "packages");
  if (!arr || arr->kind != JSON_ARR) {
    if (err && errsz) snprintf(err, errsz, "index.json: 'packages' must be an array");
    goto done;
  }
  for (int i = 0; i < arr->u.arr.len; i++) {
    Json *e = arr->u.arr.items[i];
    if (!e || e->kind != JSON_OBJ) {
      if (err && errsz) snprintf(err, errsz, "index.json: packages[%d] must be an object", i);
      goto done;
    }
    const char *name = json_get_str(e, "name", NULL);
    if (!pkg_name_valid(name)) {
      if (err && errsz) snprintf(err, errsz, "index.json: packages[%d]: bad name", i);
      goto done;
    }
    const char *latest = json_get_str(e, "latest", NULL);
    SemVer sv;
    if (!latest || semver_parse(latest, &sv) != 0 || sv.pre[0]) {
      if (err && errsz)
        snprintf(err, errsz, "index.json: package '%s': bad 'latest' version", name);
      goto done;
    }
    Json *vers = json_obj_get(e, "versions");
    if (!vers || vers->kind != JSON_ARR || vers->u.arr.len == 0) {
      if (err && errsz)
        snprintf(err, errsz, "index.json: package '%s': 'versions' must be a non-empty array", name);
      goto done;
    }
    for (int k = 0; k < vers->u.arr.len; k++) {
      Json *v = vers->u.arr.items[k];
      if (!v || v->kind != JSON_STR || semver_parse(v->u.str, &sv) != 0) {
        if (err && errsz)
          snprintf(err, errsz, "index.json: package '%s': versions[%d] not semver", name, k);
        goto done;
      }
    }
  }
  rc = 0;
done:
  json_free(j);
  return rc;
}

int reg_validate_package_meta_text(const char *text, size_t len,
                                   const char *expected_name,
                                   char *err, size_t errsz) {
  char jerr[160];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  if (!j) {
    if (err && errsz) snprintf(err, errsz, "package.json: %s", jerr);
    return -1;
  }
  int rc = -1;
  if (j->kind != JSON_OBJ) {
    if (err && errsz) snprintf(err, errsz, "package.json: must be an object");
    goto done;
  }
  const char *name = json_get_str(j, "name", NULL);
  if (!pkg_name_valid(name)) {
    if (err && errsz) snprintf(err, errsz, "package.json: invalid 'name'");
    goto done;
  }
  if (expected_name && strcmp(name, expected_name) != 0) {
    if (err && errsz)
      snprintf(err, errsz, "package.json: name '%s' != directory '%s'",
               name, expected_name);
    goto done;
  }
  const char *latest = json_get_str(j, "latest", NULL);
  SemVer sv;
  if (latest && (semver_parse(latest, &sv) != 0 || sv.pre[0])) {
    if (err && errsz) snprintf(err, errsz, "package.json: bad 'latest'");
    goto done;
  }
  rc = 0;
done:
  json_free(j);
  return rc;
}

int reg_validate_versions_text(const char *text, size_t len,
                               const char *expected_name,
                               char *err, size_t errsz) {
  char jerr[160];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  if (!j) {
    if (err && errsz) snprintf(err, errsz, "versions.json: %s", jerr);
    return -1;
  }
  RegVersionList list;
  int rc = reg_versions_parse(j, expected_name, &list, err, errsz);
  if (rc == 0) reg_versions_free(&list);
  json_free(j);
  return rc;
}
