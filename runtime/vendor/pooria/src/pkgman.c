#define _POSIX_C_SOURCE 200809L
#include "pkgman.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"
#include "fs.h"
#include "portable.h"
#include "resolver.h"
#include "semver.h"
#include "sha256.h"
#include "zip.h"

/* ------------------------------------------------------------- path utils */

/* Bounded path join: d = a + "/" + b (no extra slash when a already ends
 * with one, none when a is empty). Manual copy: never truncates silently
 * into overlapping buffers and keeps -Wall -Wextra quiet. */
static void pcat2(char *d, size_t n, const char *a, const char *b) {
  if (n == 0) return;
  size_t i = 0;
  while (a[i] && i + 1 < n) {
    d[i] = a[i];
    i++;
  }
  if (i > 0 && d[i - 1] != '/' && i + 1 < n) d[i++] = '/';
  size_t k = 0;
  while (b[k] && i + 1 < n) d[i++] = b[k++];
  d[i] = '\0';
}

static void pcat3(char *d, size_t n, const char *a, const char *b,
                  const char *c) {
  char t[PATH_MAX];
  pcat2(t, sizeof t, a, b);
  pcat2(d, n, t, c);
}

/* ------------------------------------------------------------- dir listing */

typedef struct {
  char **names;
  int n;
} NameList;

static int cmp_strp(const void *a, const void *b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void nl_free(NameList *l) {
  for (int i = 0; i < l->n; i++) free(l->names[i]);
  free(l->names);
  l->names = NULL;
  l->n = 0;
}

/* Sorted directory entries (excluding . and ..). 0 on success. */
static int nl_list(const char *dir, NameList *out) {
  out->names = NULL;
  out->n = 0;
  DIR *d = opendir(dir);
  if (!d) return -1;
  int cap = 0;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
      continue;
    if (out->n == cap) {
      cap = cap ? cap * 2 : 32;
      out->names = por_realloc(out->names, (size_t)cap * sizeof(char *));
    }
    out->names[out->n++] = por_strdup(de->d_name);
  }
  closedir(d);
  if (out->n > 1)
    qsort(out->names, (size_t)out->n, sizeof(char *), cmp_strp);
  return 0;
}

/* --------------------------------------------------------------- helpers */

char *pkg_project_root(const char *from_dir) {
  char *root = NULL;
  if (fs_find_root(from_dir ? from_dir : ".", "pooria.json", &root) != 0)
    return NULL;
  return root;
}

static int load_project(const char *root, Manifest *m, char *err,
                        size_t errsz) {
  char *path = fs_join(root, "pooria.json");
  int rc = manifest_load(path, m, err, errsz);
  free(path);
  return rc;
}

/* ------------------------------------------------------ integrity metadata */

static int collect_files(const char *dir, const char *rel, char ***out,
                         int *n, int *cap) {
  char abs[PATH_MAX];
  if (rel[0] == '\0')
    snprintf(abs, sizeof abs, "%s", dir);
  else
    pcat2(abs, sizeof abs, dir, rel);
  NameList e;
  if (nl_list(abs, &e) != 0) return -1;
  for (int i = 0; i < e.n; i++) {
    if (strcmp(e.names[i], ".integrity.json") == 0) continue;
    char child_rel[PATH_MAX];
    if (rel[0] == '\0')
      snprintf(child_rel, sizeof child_rel, "%s", e.names[i]);
    else
      pcat2(child_rel, sizeof child_rel, rel, e.names[i]);
    char child_abs[PATH_MAX];
    pcat2(child_abs, sizeof child_abs, dir, child_rel);
    struct stat st;
    if (lstat(child_abs, &st) != 0) {
      nl_free(&e);
      return -1;
    }
    if (S_ISLNK(st.st_mode)) {
      nl_free(&e);
      return -1; /* symlinks are never part of a package */
    }
    if (S_ISDIR(st.st_mode)) {
      if (collect_files(dir, child_rel, out, n, cap) != 0) {
        nl_free(&e);
        return -1;
      }
    } else {
      if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 32;
        *out = por_realloc(*out, (size_t)*cap * sizeof(char *));
      }
      (*out)[(*n)++] = por_strdup(child_rel);
    }
  }
  nl_free(&e);
  return 0;
}

static int pkg_write_integrity(const char *pkg_dir) {
  char **files = NULL;
  int n = 0, cap = 0;
  if (collect_files(pkg_dir, "", &files, &n, &cap) != 0) {
    for (int i = 0; i < n; i++) free(files[i]);
    free(files);
    return -1;
  }
  if (n > 1) qsort(files, (size_t)n, sizeof(char *), cmp_strp);
  Buf b;
  buf_init(&b);
  buf_puts(&b, "{\n  \"version\": 1,\n  \"files\": {\n");
  for (int i = 0; i < n; i++) {
    char abs[PATH_MAX];
    pcat2(abs, sizeof abs, pkg_dir, files[i]);
    char hex[65];
    if (sha256_file(abs, hex) != 0) {
      buf_free(&b);
      for (int k = 0; k < n; k++) free(files[k]);
      free(files);
      return -1;
    }
    buf_printf(&b, "    \"%s\": \"%s\"%s\n", files[i], hex,
               i + 1 < n ? "," : "");
  }
  buf_puts(&b, "  }\n}\n");
  char *path = fs_join(pkg_dir, ".integrity.json");
  int rc = fs_write_file(path, b.data, b.len);
  free(path);
  buf_free(&b);
  for (int i = 0; i < n; i++) free(files[i]);
  free(files);
  return rc;
}

/* 0 = intact, -1 = problem (err filled). */
static int pkg_check_integrity(const char *pkg_dir, char *err, size_t errsz) {
  char *path = fs_join(pkg_dir, ".integrity.json");
  size_t tlen = 0;
  char *txt = fs_read_file(path, &tlen);
  free(path);
  if (!txt) {
    snprintf(err, errsz, "missing .integrity.json");
    return -1;
  }
  char jerr[256];
  Json *doc = json_parse(txt, tlen, jerr, sizeof jerr);
  free(txt);
  if (!doc || doc->kind != JSON_OBJ) {
    snprintf(err, errsz, "unreadable .integrity.json: %s",
             doc ? "not an object" : jerr);
    if (doc) json_free(doc);
    return -1;
  }
  Json *files = json_obj_get(doc, "files");
  if (!files || files->kind != JSON_OBJ) {
    json_free(doc);
    snprintf(err, errsz, ".integrity.json has no 'files' table");
    return -1;
  }
  for (int i = 0; i < files->u.obj.len; i++) {
    const char *rel = files->u.obj.keys[i];
    Json *wantj = files->u.obj.vals[i];
    if (!rel || !wantj || wantj->kind != JSON_STR) continue;
    char abs[PATH_MAX];
    pcat2(abs, sizeof abs, pkg_dir, rel);
    char hex[65];
    if (sha256_file(abs, hex) != 0) {
      snprintf(err, errsz, "missing or unreadable file: %s", rel);
      json_free(doc); /* format first: rel points into doc */
      return -1;
    }
    if (strcmp(hex, wantj->u.str) != 0) {
      snprintf(err, errsz, "checksum mismatch: %s", rel);
      json_free(doc); /* format first: rel/wantj point into doc */
      return -1;
    }
  }
  char **actual = NULL;
  int n = 0, cap = 0;
  if (collect_files(pkg_dir, "", &actual, &n, &cap) != 0) {
    json_free(doc);
    snprintf(err, errsz, "cannot enumerate files");
    return -1;
  }
  for (int i = 0; i < n; i++) {
    if (!json_obj_has(files, actual[i])) {
      snprintf(err, errsz, "unexpected file: %s", actual[i]);
      for (int k = 0; k < n; k++) free(actual[k]);
      free(actual);
      json_free(doc);
      return -1;
    }
  }
  for (int k = 0; k < n; k++) free(actual[k]);
  free(actual);
  json_free(doc);
  return 0;
}

/* ----------------------------------------------------------- registry open */

static int reg_open(Registry *r, const char *flag, const char *manifest_reg,
                    int offline, char *err, size_t errsz) {
  char *base = reg_resolve_base(flag, manifest_reg);
  int rc = reg_init(r, base, err, errsz);
  free(base);
  if (rc == 0 && offline) r->offline = 1;
  return rc;
}

/* ---------------------------------------------------------- resolver glue */

static int gv_callback(void *ud, const char *name, RegVersionList *out,
                       char *err, size_t errsz) {
  Registry *r = ud;
  Json *j = reg_versions(r, name, err, errsz);
  if (!j) return -1;
  int rc = reg_versions_parse(j, name, out, err, errsz);
  json_free(j);
  return rc;
}

typedef struct {
  char *root;
  Manifest m;
  Registry r;
  Lockfile lk;
  int installed_n, unchanged_n;
} IRun;

static int sync_packages(IRun *run, const Lockfile *pins, char *err,
                         size_t errsz) {
  const char **rnames = por_calloc((size_t)(run->m.ndeps + 1), sizeof(char *));
  const char **rranges = por_calloc((size_t)(run->m.ndeps + 1), sizeof(char *));
  for (int i = 0; i < run->m.ndeps; i++) {
    rnames[i] = run->m.deps[i].name;
    rranges[i] = run->m.deps[i].range;
  }
  ResolveInput in;
  memset(&in, 0, sizeof in);
  in.get_versions = gv_callback;
  in.ud = &run->r;
  in.pins = pins;
  ResolveResult res;
  int rrc = resolve_run((const char *const *)rnames,
                        (const char *const *)rranges, run->m.ndeps, &in, &res,
                        err, errsz);
  free(rnames);
  free(rranges);
  if (rrc != 0) return -1;

  char *home = fs_pooria_home();
  if (!home) {
    resolve_result_free(&res);
    snprintf(err, errsz, "cannot determine the package cache directory");
    return -1;
  }
  char cache_root[PATH_MAX];
  pcat3(cache_root, sizeof cache_root, home, "cache", "packages");
  free(home);

  for (int i = 0; i < res.n; i++) {
    const ResolveEntry *e = &res.items[i];
    /* artifact: cache dir, verified against the resolved sha256 */
    char cache_dir[PATH_MAX], cache_file[PATH_MAX], fname[300];
    pcat3(cache_dir, sizeof cache_dir, cache_root, e->name, e->version);
    snprintf(fname, sizeof fname, "%s-%s.ppkg", e->name, e->version);
    pcat2(cache_file, sizeof cache_file, cache_dir, fname);
    if (fs_is_file(cache_file)) {
      char hex[65];
      if (sha256_file(cache_file, hex) != 0) {
        resolve_result_free(&res);
        snprintf(err, errsz, "cannot hash cached artifact");
        return -1;
      }
      if (strcmp(hex, e->sha256) != 0) {
        /* corrupt cache: drop and refetch (reg_download re-verifies) */
        fs_remove_file(cache_file);
        if (reg_download(&run->r, e->artifact, e->sha256, cache_file, err,
                         errsz) != 0) {
          resolve_result_free(&res);
          return -1;
        }
      }
    } else if (reg_download(&run->r, e->artifact, e->sha256, cache_file, err,
                            errsz) != 0) {
      resolve_result_free(&res);
      return -1;
    }

    /* installed location */
    char pkg_dir[PATH_MAX], pkg_parent[PATH_MAX], tmp[PATH_MAX + 64];
    pcat3(pkg_dir, sizeof pkg_dir, run->root, ".pooria/packages", e->name);
    pcat2(pkg_dir, sizeof pkg_dir, pkg_dir, e->version);
    if (fs_exists(pkg_dir)) {
      run->unchanged_n++;
      continue;
    }
    pcat3(pkg_parent, sizeof pkg_parent, run->root, ".pooria", "packages");
    pcat2(pkg_parent, sizeof pkg_parent, pkg_parent, e->name);
    fs_mkdir_p(pkg_parent);
    snprintf(tmp, sizeof tmp, "%s/.extract-%ld", pkg_parent, (long)getpid());
    fs_rm_rf(tmp);
    size_t alen = 0;
    uint8_t *adata = (uint8_t *)fs_read_file(cache_file, &alen);
    if (!adata) {
      snprintf(err, errsz, "cannot read cached artifact");
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    int zrc = zip_extract(adata, alen, tmp, err, errsz);
    free(adata);
    if (zrc != 0) {
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    /* the archive's manifest must agree with the resolution */
    char *mpath = fs_join(tmp, "pooria.json");
    Manifest im;
    char merr[512];
    if (manifest_load(mpath, &im, merr, sizeof merr) != 0) {
      snprintf(err, errsz, "%s@%s: invalid package manifest: %s", e->name,
               e->version, merr);
      free(mpath);
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    free(mpath);
    if (strcmp(im.name, e->name) != 0 || strcmp(im.version, e->version) != 0) {
      snprintf(err, errsz, "%s@%s: package manifest declares %s@%s (mismatch)",
               e->name, e->version, im.name, im.version);
      manifest_free(&im);
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    manifest_free(&im);
    if (pkg_write_integrity(tmp) != 0) {
      snprintf(err, errsz, "%s@%s: cannot record integrity metadata", e->name,
               e->version);
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    if (fs_rename(tmp, pkg_dir) != 0) {
      snprintf(err, errsz, "cannot move package into place (%s)",
               strerror(errno));
      fs_rm_rf(tmp);
      resolve_result_free(&res);
      return -1;
    }
    run->installed_n++;
    printf("+ %s %s\n", e->name, e->version);
  }

  /* prune packages/versions the resolution no longer wants */
  char pkgroot[PATH_MAX];
  pcat3(pkgroot, sizeof pkgroot, run->root, ".pooria", "packages");
  NameList names;
  if (nl_list(pkgroot, &names) == 0) {
    for (int i = 0; i < names.n; i++) {
      char ndir[PATH_MAX];
      pcat2(ndir, sizeof ndir, pkgroot, names.names[i]);
      const ResolveEntry *want = NULL;
      for (int j = 0; j < res.n; j++) {
        if (strcmp(res.items[j].name, names.names[i]) == 0) {
          want = &res.items[j];
          break;
        }
      }
      if (!want) {
        fs_rm_rf(ndir);
        continue;
      }
      NameList vers;
      if (nl_list(ndir, &vers) != 0) continue;
      for (int k = 0; k < vers.n; k++) {
        if (strcmp(vers.names[k], want->version) != 0) {
          char vdir[PATH_MAX];
          pcat2(vdir, sizeof vdir, ndir, vers.names[k]);
          fs_rm_rf(vdir);
        }
      }
      nl_free(&vers);
    }
    nl_free(&names);
  }

  /* rewrite the lockfile from this resolution */
  Lockfile nlk;
  lockfile_init(&nlk);
  nlk.registry = por_strdup(run->r.base);
  for (int i = 0; i < res.n; i++) {
    const ResolveEntry *e = &res.items[i];
    lockfile_set(&nlk, e->name, e->version, e->repository, e->artifact,
                 e->sha256, e->dep_names, e->dep_ranges, e->ndeps);
  }
  char *lpath = fs_join(run->root, "pooria.lock");
  int src = lockfile_save(&nlk, lpath);
  free(lpath);
  if (src != 0) {
    lockfile_free(&nlk);
    resolve_result_free(&res);
    snprintf(err, errsz, "cannot write pooria.lock");
    return -1;
  }
  lockfile_free(&run->lk);
  run->lk = nlk; /* move */
  resolve_result_free(&res);
  return 0;
}

static int irun_open(IRun *run, const char *root, const char *registry_flag,
                     int offline, char *err, size_t errsz) {
  memset(run, 0, sizeof *run);
  run->root = por_strdup(root);
  if (load_project(root, &run->m, err, errsz) != 0) {
    free(run->root);
    run->root = NULL;
    return -1;
  }
  if (reg_open(&run->r, registry_flag, run->m.registry, offline, err,
               errsz) != 0) {
    manifest_free(&run->m);
    free(run->root);
    run->root = NULL;
    return -1;
  }
  lockfile_init(&run->lk);
  char *lpath = fs_join(root, "pooria.lock");
  if (fs_exists(lpath)) {
    char lerr[512];
    if (lockfile_load(lpath, &run->lk, lerr, sizeof lerr) != 0) {
      fprintf(stderr, "pooria: ignoring invalid lockfile: %s\n", lerr);
      lockfile_free(&run->lk);
      lockfile_init(&run->lk);
    }
  }
  free(lpath);
  return 0;
}

/* An explicit --registry becomes the project's registry field so later
 * install/remove/update/verify runs are reproducible without retyping it
 * (precedence --registry > $POORIA_REGISTRY > manifest > config > default
 * is unchanged for one-shot overrides). */
static int persist_registry(const char *root, Manifest *m,
                            const char *registry_flag, char *err,
                            size_t errsz) {
  if (!registry_flag || !registry_flag[0]) return 0;
  if (m->registry && strcmp(m->registry, registry_flag) == 0) return 0;
  free(m->registry);
  m->registry = por_strdup(registry_flag);
  char *mpath = fs_join(root, "pooria.json");
  int rc = manifest_save(m, mpath);
  free(mpath);
  if (rc != 0) snprintf(err, errsz, "cannot update pooria.json");
  return rc;
}

static void irun_close(IRun *run) {
  manifest_free(&run->m);
  lockfile_free(&run->lk);
  reg_free(&run->r);
  free(run->root);
  memset(run, 0, sizeof *run);
}

/* ------------------------------------------------------------ parse helper */

static int parse_spec(const char *spec, char *name, size_t nsz, char *range,
                      size_t rsz, char *err, size_t errsz) {
  const char *at = strchr(spec, '@');
  size_t nlen = at ? (size_t)(at - spec) : strlen(spec);
  if (nlen == 0 || nlen >= nsz) {
    snprintf(err, errsz, "invalid package spec '%s'", spec);
    return -1;
  }
  memcpy(name, spec, nlen);
  name[nlen] = '\0';
  if (!pkg_name_valid(name)) {
    snprintf(err, errsz, "invalid package name '%s'", name);
    return -1;
  }
  snprintf(range, rsz, "%s", at ? at + 1 : "");
  if (range[0]) {
    char rerr[256];
    if (ver_range_valid(range, rerr, sizeof rerr) != 0) {
      snprintf(err, errsz, "invalid version range '%s': %s", range, rerr);
      return -1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------- commands */

int pkg_init(const char *dir, char *err, size_t errsz) {
  const char *target = (dir && dir[0]) ? dir : ".";
  char tpath[PATH_MAX];
  snprintf(tpath, sizeof tpath, "%s", target);
  while (tpath[0] && tpath[strlen(tpath) - 1] == '/')
    tpath[strlen(tpath) - 1] = '\0';
  if (!tpath[0]) snprintf(tpath, sizeof tpath, ".");
  char *mp0 = fs_join(tpath, "pooria.json");
  int exists = fs_exists(mp0);
  free(mp0);
  if (exists) {
    snprintf(err, errsz, "%s already contains a project", tpath);
    return -1;
  }
  if (fs_mkdir_p(tpath) != 0) {
    snprintf(err, errsz, "cannot create %s", tpath);
    return -1;
  }
  /* project name from the directory, sanitized to the manifest rules */
  char *base = fs_basename(tpath);
  char name[65];
  size_t j = 0;
  if (base) {
    for (size_t i = 0; base[i] && j + 1 < sizeof name; i++) {
      char c = base[i];
      if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '_' || c == '-')
        name[j++] = c;
      else if (c == ' ')
        name[j++] = '-';
    }
  }
  free(base);
  name[j] = '\0';
  size_t s = 0;
  while (name[s] == '.' || name[s] == '_' || name[s] == '-') s++;
  memmove(name, name + s, strlen(name + s) + 1);
  size_t L = strlen(name);
  while (L > 0 && (name[L - 1] == '.' || name[L - 1] == '_' ||
                   name[L - 1] == '-'))
    name[--L] = '\0';
  if (!pkg_name_valid(name)) snprintf(name, sizeof name, "app");

  Manifest m;
  memset(&m, 0, sizeof m);
  m.name = por_strdup(name);
  m.version = por_strdup("0.1.0");
  m.main = por_strdup(MANIFEST_DEFAULT_MAIN);
  m.pooria = por_strdup(MANIFEST_DEFAULT_POORIA);
  char *mpath = fs_join(tpath, "pooria.json");
  if (manifest_save(&m, mpath) != 0) {
    free(mpath);
    manifest_free(&m);
    snprintf(err, errsz, "cannot write pooria.json");
    return -1;
  }
  free(mpath);
  manifest_free(&m);

  char srcdir[PATH_MAX], mainp[PATH_MAX];
  pcat2(srcdir, sizeof srcdir, tpath, "src");
  fs_mkdir_p(srcdir);
  pcat2(mainp, sizeof mainp, srcdir, "main.pooria");
  if (!fs_exists(mainp)) {
    const char *hello =
        "-- created by `por init`\n"
        "print(\"Hello, POORIA!\").\n";
    if (fs_write_file(mainp, hello, strlen(hello)) != 0) {
      snprintf(err, errsz, "cannot write %s", mainp);
      return -1;
    }
  }

  /* an empty lockfile so verify works immediately */
  Lockfile lk;
  lockfile_init(&lk);
  char *lpath = fs_join(tpath, "pooria.lock");
  int src = lockfile_save(&lk, lpath);
  free(lpath);
  lockfile_free(&lk);
  if (src != 0) {
    snprintf(err, errsz, "cannot write pooria.lock");
    return -1;
  }

  /* ignore local state in git */
  char *gip = fs_join(tpath, ".gitignore");
  if (!fs_exists(gip)) {
    const char *gi = ".pooria/\n*.pbc\ndist/\n";
    fs_write_file(gip, gi, strlen(gi));
  }
  free(gip);
  printf("created %s/pooria.json\n", tpath);
  printf("created %s/src/main.pooria\n", tpath);
  printf("created %s/pooria.lock\n", tpath);
  return 0;
}

int pkg_install(const char *add_spec, const char *registry_flag,
                int offline_flag, char *err, size_t errsz) {
  char *root = pkg_project_root(NULL);
  if (!root) {
    snprintf(err, errsz,
             "not a POORIA project (no pooria.json here or above; "
             "run 'por init' first)");
    return -1;
  }
  IRun run;
  if (irun_open(&run, root, registry_flag, offline_flag, err, errsz) != 0) {
    free(root);
    return -1;
  }
  if (add_spec && add_spec[0]) {
    char name[129], range[256];
    if (parse_spec(add_spec, name, sizeof name, range, sizeof range, err,
                   errsz) != 0) {
      irun_close(&run);
      free(root);
      return -1;
    }
    int have = -1;
    for (int i = 0; i < run.m.ndeps; i++)
      if (strcmp(run.m.deps[i].name, name) == 0) have = i;
    if (have >= 0) {
      free(run.m.deps[have].range);
      run.m.deps[have].range = por_strdup(range[0] ? range : "*");
    } else {
      ManifestDep *grown = por_realloc(run.m.deps,
                                       sizeof(ManifestDep) *
                                           (size_t)(run.m.ndeps + 1));
      run.m.deps = grown;
      run.m.deps[run.m.ndeps].name = por_strdup(name);
      run.m.deps[run.m.ndeps].range = por_strdup(range[0] ? range : "*");
      run.m.ndeps++;
    }
    char *mpath = fs_join(root, "pooria.json");
    int saved = manifest_save(&run.m, mpath);
    free(mpath);
    if (saved != 0) {
      irun_close(&run);
      free(root);
      snprintf(err, errsz, "cannot update pooria.json");
      return -1;
    }
  }
  if (persist_registry(root, &run.m, registry_flag, err, errsz) != 0) {
    irun_close(&run);
    free(root);
    return -1;
  }
  int rc = sync_packages(&run, &run.lk, err, errsz);
  if (rc == 0)
    printf("%d package(s) installed, %d already up to date\n",
           run.installed_n, run.unchanged_n);
  irun_close(&run);
  free(root);
  return rc;
}

int pkg_remove(const char *name, const char *registry_flag, char *err,
               size_t errsz) {
  if (!name || !pkg_name_valid(name)) {
    snprintf(err, errsz, "invalid package name '%s'", name ? name : "");
    return -1;
  }
  char *root = pkg_project_root(NULL);
  if (!root) {
    snprintf(err, errsz, "not a POORIA project (no pooria.json found)");
    return -1;
  }
  IRun run;
  if (irun_open(&run, root, registry_flag, 0, err, errsz) != 0) {
    free(root);
    return -1;
  }
  int have = -1;
  for (int i = 0; i < run.m.ndeps; i++)
    if (strcmp(run.m.deps[i].name, name) == 0) have = i;
  if (have < 0) {
    snprintf(err, errsz, "'%s' is not a dependency of this project", name);
    irun_close(&run);
    free(root);
    return -1;
  }
  free(run.m.deps[have].name);
  free(run.m.deps[have].range);
  for (int i = have; i + 1 < run.m.ndeps; i++)
    run.m.deps[i] = run.m.deps[i + 1];
  run.m.ndeps--;
  char *mpath = fs_join(root, "pooria.json");
  int saved = manifest_save(&run.m, mpath);
  free(mpath);
  if (saved != 0) {
    irun_close(&run);
    free(root);
    snprintf(err, errsz, "cannot update pooria.json");
    return -1;
  }
  if (persist_registry(root, &run.m, registry_flag, err, errsz) != 0) {
    irun_close(&run);
    free(root);
    return -1;
  }
  int rc = sync_packages(&run, &run.lk, err, errsz);
  if (rc == 0) printf("removed %s\n", name);
  irun_close(&run);
  free(root);
  return rc;
}

int pkg_update(const char *name_or_null, const char *registry_flag, char *err,
               size_t errsz) {
  char *root = pkg_project_root(NULL);
  if (!root) {
    snprintf(err, errsz, "not a POORIA project (no pooria.json found)");
    return -1;
  }
  IRun run;
  if (irun_open(&run, root, registry_flag, 0, err, errsz) != 0) {
    free(root);
    return -1;
  }
  if (name_or_null && !pkg_name_valid(name_or_null)) {
    snprintf(err, errsz, "invalid package name '%s'", name_or_null);
    irun_close(&run);
    free(root);
    return -1;
  }
  /* keep pins for everything we are NOT updating */
  Lockfile pins;
  lockfile_init(&pins);
  for (int i = 0; i < run.lk.npkgs; i++) {
    const LockPkg *e = &run.lk.pkgs[i];
    if (name_or_null && strcmp(e->name, name_or_null) == 0) continue;
    lockfile_set(&pins, e->name, e->version, e->resolved, e->artifact,
                 e->sha256, e->dep_names, e->dep_ranges, e->ndeps);
  }
  Lockfile before;
  lockfile_init(&before);
  for (int i = 0; i < run.lk.npkgs; i++) {
    const LockPkg *e = &run.lk.pkgs[i];
    lockfile_set(&before, e->name, e->version, e->resolved, e->artifact,
                 e->sha256, e->dep_names, e->dep_ranges, e->ndeps);
  }
  if (persist_registry(root, &run.m, registry_flag, err, errsz) != 0) {
    lockfile_free(&pins);
    lockfile_free(&before);
    irun_close(&run);
    free(root);
    return -1;
  }
  int rc = sync_packages(&run, &pins, err, errsz);
  if (rc == 0) {
    int changed = 0;
    for (int i = 0; i < run.lk.npkgs; i++) {
      const LockPkg *e = &run.lk.pkgs[i];
      const LockPkg *old = lockfile_get(&before, e->name);
      if (old && strcmp(old->version, e->version) != 0) {
        printf("~ %s %s -> %s\n", e->name, old->version, e->version);
        changed++;
      }
    }
    if (changed == 0)
      printf("all %d package(s) already up to date\n", run.lk.npkgs);
    else
      printf("%d package(s) updated\n", changed);
  }
  lockfile_free(&pins);
  lockfile_free(&before);
  irun_close(&run);
  free(root);
  return rc;
}

int pkg_list(char *err, size_t errsz) {
  (void)err;
  (void)errsz;
  char *root = pkg_project_root(NULL);
  if (!root) {
    fprintf(stderr, "pooria: not a POORIA project (no pooria.json found)\n");
    return 1;
  }
  char pkgroot[PATH_MAX];
  pcat3(pkgroot, sizeof pkgroot, root, ".pooria", "packages");
  free(root);
  NameList names;
  if (nl_list(pkgroot, &names) != 0) {
    printf("(no packages installed)\n");
    return 0;
  }
  char **lines = NULL;
  int n = 0, cap = 0;
  for (int i = 0; i < names.n; i++) {
    char ndir[PATH_MAX];
    pcat2(ndir, sizeof ndir, pkgroot, names.names[i]);
    NameList vers;
    if (nl_list(ndir, &vers) != 0) continue;
    for (int k = 0; k < vers.n; k++) {
      if (n == cap) {
        cap = cap ? cap * 2 : 32;
        lines = por_realloc(lines, (size_t)cap * sizeof(char *));
      }
      char line[400];
      snprintf(line, sizeof line, "%s %s", names.names[i], vers.names[k]);
      lines[n++] = por_strdup(line);
    }
    nl_free(&vers);
  }
  nl_free(&names);
  if (n == 0) {
    printf("(no packages installed)\n");
  } else {
    qsort(lines, (size_t)n, sizeof(char *), cmp_strp);
    for (int i = 0; i < n; i++) printf("%s\n", lines[i]);
  }
  for (int i = 0; i < n; i++) free(lines[i]);
  free(lines);
  return 0;
}

int pkg_verify(char *err, size_t errsz) {
  char *root = pkg_project_root(NULL);
  if (!root) {
    snprintf(err, errsz, "not a POORIA project (no pooria.json found)");
    return -1;
  }
  char *lpath = fs_join(root, "pooria.lock");
  Lockfile lk;
  lockfile_init(&lk);
  if (lockfile_load(lpath, &lk, err, errsz) != 0) {
    free(lpath);
    free(root);
    return -1;
  }
  free(lpath);
  int problems = 0;
  int total = lk.npkgs;
  for (int i = 0; i < lk.npkgs; i++) {
    const LockPkg *e = &lk.pkgs[i];
    char pkg_dir[PATH_MAX];
    pcat3(pkg_dir, sizeof pkg_dir, root, ".pooria/packages", e->name);
    pcat2(pkg_dir, sizeof pkg_dir, pkg_dir, e->version);
    char sub[512];
    if (!fs_exists(pkg_dir)) {
      fprintf(stderr, "MISSING %s@%s (run: por install)\n", e->name,
              e->version);
      problems++;
      continue;
    }
    if (pkg_check_integrity(pkg_dir, sub, sizeof sub) != 0) {
      fprintf(stderr, "FAILED %s@%s: %s\n", e->name, e->version, sub);
      problems++;
      continue;
    }
    /* the embedded manifest must agree with the lock */
    char *mpath = fs_join(pkg_dir, "pooria.json");
    Manifest im;
    memset(&im, 0, sizeof im);
    char merr[512];
    merr[0] = '\0';
    if (manifest_load(mpath, &im, merr, sizeof merr) != 0) {
      fprintf(stderr, "FAILED %s@%s: unreadable package manifest: %s\n",
              e->name, e->version, merr);
      free(mpath);
      problems++;
      continue;
    }
    free(mpath);
    if (strcmp(im.name, e->name) != 0 || strcmp(im.version, e->version) != 0) {
      fprintf(stderr, "FAILED %s@%s: package manifest declares %s@%s\n",
              e->name, e->version, im.name, im.version);
      manifest_free(&im);
      problems++;
      continue;
    }
    manifest_free(&im);
    /* a cached artifact must still hash to the locked value */
    char *home = fs_pooria_home();
    if (home) {
      char cache_dir[PATH_MAX], cache_file[PATH_MAX], fname[300];
      pcat3(cache_dir, sizeof cache_dir, home, "cache/packages", e->name);
      pcat2(cache_dir, sizeof cache_dir, cache_dir, e->version);
      snprintf(fname, sizeof fname, "%s-%s.ppkg", e->name, e->version);
      pcat2(cache_file, sizeof cache_file, cache_dir, fname);
      if (fs_is_file(cache_file)) {
        char hex[65];
        if (sha256_file(cache_file, hex) == 0 && strcmp(hex, e->sha256) != 0) {
          fprintf(stderr, "FAILED %s@%s: cached artifact checksum mismatch\n",
                  e->name, e->version);
          problems++;
        }
      }
      free(home);
    }
    printf("ok %s@%s\n", e->name, e->version);
  }
  lockfile_free(&lk);
  free(root);
  if (problems) {
    snprintf(err, errsz, "%d integrity problem(s) found", problems);
    return -1;
  }
  printf("verified %d package(s)\n", total);
  return 0;
}

int pkg_search(const char *query, const char *registry_flag, char *err,
               size_t errsz) {
  Registry r;
  if (reg_open(&r, registry_flag, NULL, 0, err, errsz) != 0) return -1;
  RegHit *hits = NULL;
  int nhits = 0;
  if (reg_search(&r, query ? query : "", &hits, &nhits, err, errsz) != 0) {
    /* offline fallback: same base, cache only */
    reg_free(&r);
    if (reg_open(&r, registry_flag, NULL, 1, err, errsz) != 0) return -1;
    if (reg_search(&r, query ? query : "", &hits, &nhits, err, errsz) != 0) {
      reg_free(&r);
      return -1;
    }
    fprintf(stderr,
            "pooria: registry unreachable; results come from the cache\n");
  }
  for (int i = 0; i < nhits; i++)
    printf("%-32s %-12s %s\n", hits[i].name,
           hits[i].latest ? hits[i].latest : "?",
           hits[i].description ? hits[i].description : "");
  if (nhits == 0) printf("no packages match\n");
  reg_hits_free(hits, nhits);
  reg_free(&r);
  return 0;
}

int pkg_info(const char *name, const char *registry_flag, char *err,
             size_t errsz) {
  if (!name || !pkg_name_valid(name)) {
    snprintf(err, errsz, "invalid package name '%s'", name ? name : "");
    return -1;
  }
  Registry r;
  if (reg_open(&r, registry_flag, NULL, 0, err, errsz) != 0) return -1;
  int used_cache = 0;
  Json *meta = NULL;
  if (!r.offline) meta = reg_package_meta(&r, name, err, errsz);
  if (!meta) {
    reg_free(&r);
    if (reg_open(&r, registry_flag, NULL, 1, err, errsz) != 0) return -1;
    meta = reg_package_meta(&r, name, err, errsz);
    used_cache = 1;
  }
  if (!meta) {
    reg_free(&r);
    return -1;
  }
  if (used_cache)
    fprintf(stderr,
            "pooria: registry unreachable; info comes from the cache\n");
  printf("name: %s\n", json_get_str(meta, "name", name));
  printf("latest: %s\n", json_get_str(meta, "latest", "?"));
  const char *desc = json_get_str(meta, "description", NULL);
  if (desc && *desc) printf("description: %s\n", desc);
  const char *homep = json_get_str(meta, "homepage", NULL);
  if (homep && *homep) printf("homepage: %s\n", homep);
  const char *repo = json_get_str(meta, "repository", NULL);
  if (repo && *repo) printf("repository: %s\n", repo);
  Json *kws = json_obj_get(meta, "keywords");
  if (kws && kws->kind == JSON_ARR && kws->u.arr.len > 0) {
    printf("keywords:");
    for (int i = 0; i < kws->u.arr.len; i++)
      if (kws->u.arr.items[i]->kind == JSON_STR)
        printf(" %s", kws->u.arr.items[i]->u.str);
    printf("\n");
  }
  json_free(meta);

  char e2[512];
  Json *vj = reg_versions(&r, name, e2, sizeof e2);
  RegVersionList vl;
  memset(&vl, 0, sizeof vl);
  if (vj && reg_versions_parse(vj, name, &vl, e2, sizeof e2) == 0) {
    printf("versions (%d):\n", vl.n);
    for (int i = 0; i < vl.n; i++)
      printf("  %s%s\n", vl.items[i].version,
             vl.items[i].yanked ? " (yanked)" : "");
  } else {
    printf("versions: (unavailable: %s)\n", e2);
  }
  if (vj) json_free(vj);
  reg_versions_free(&vl);
  reg_free(&r);
  return 0;
}

/* ------------------------------------------------------------ module bridge */

char *pkg_module_source(const char *name, const char *from_dir,
                        char **out_key, char **out_src_name) {
  char *root = NULL;
  if (fs_find_root(from_dir ? from_dir : ".", "pooria.json", &root) != 0)
    return NULL;
  char *lpath = fs_join(root, "pooria.lock");
  Lockfile lk;
  lockfile_init(&lk);
  char lerr[256];
  int have_lock = lockfile_load(lpath, &lk, lerr, sizeof lerr) == 0;
  free(lpath);
  char version[64];
  version[0] = '\0';
  if (have_lock) {
    const LockPkg *e = lockfile_get(&lk, name);
    if (e) snprintf(version, sizeof version, "%s", e->version);
  }
  lockfile_free(&lk);
  if (!version[0]) {
    /* no lock entry: use the single installed version, else the highest */
    char ndir[PATH_MAX];
    pcat3(ndir, sizeof ndir, root, ".pooria/packages", name);
    NameList vers;
    if (nl_list(ndir, &vers) != 0) {
      free(root);
      return NULL;
    }
    SemVer best;
    int have_best = 0;
    for (int i = 0; i < vers.n; i++) {
      SemVer v;
      if (semver_parse(vers.names[i], &v) != 0) continue;
      if (!have_best || semver_cmp(&v, &best) > 0) {
        snprintf(version, sizeof version, "%s", vers.names[i]);
        best = v;
        have_best = 1;
      }
    }
    nl_free(&vers);
    if (!have_best) {
      free(root);
      return NULL;
    }
  }

  char pkg_dir[PATH_MAX];
  pcat3(pkg_dir, sizeof pkg_dir, root, ".pooria/packages", name);
  pcat2(pkg_dir, sizeof pkg_dir, pkg_dir, version);
  char *mpath = fs_join(pkg_dir, "pooria.json");
  Manifest im;
  char merr[256];
  if (manifest_load(mpath, &im, merr, sizeof merr) != 0) {
    free(mpath);
    free(root);
    return NULL;
  }
  free(mpath);
  /* manifest_load validated 'main' as a package-relative safe path */
  char *text_path = fs_join(pkg_dir, im.main);
  manifest_free(&im);
  size_t tlen = 0;
  char *src = fs_read_file(text_path, &tlen);
  if (!src) {
    free(text_path);
    free(root);
    return NULL;
  }
  char key[300];
  snprintf(key, sizeof key, "pkg:%s@%s", name, version);
  *out_key = por_strdup(key);
  *out_src_name = text_path; /* transferred */
  free(root);
  return src;
}
