#define _POSIX_C_SOURCE 200809L
/* `por publish`: validate a package, pack a release artifact, optionally
 * upload it to GitHub Releases through the authenticated GitHub CLI.
 * Nothing here ever runs automatically and no credential is ever printed. */
#include "pkgman.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <unistd.h>

#include "portable.h"

#include "common.h"
#include "compile.h"
#include "fs.h"
#include "registry.h"
#include "sha256.h"
#include "zip.h"

extern char **environ;

/* ------------------------------------------------------------ file walker */

typedef struct {
  const char *name;
  int is_root_dir;
} PackExclude;

static const PackExclude k_exclude[] = {
    {".pooria", 1}, {".git", 1}, {"dist", 1}, {"node_modules", 1},
    {"pooria.lock", 0}, {".gitignore", 0},
    /* third-party build-time sources and CI metadata are not part of a
     * package's POORIA surface (repos keep them for toolchain builds) */
    {"vendor", 1}, {".github", 1},
};

static int pack_skip(const char *name, int is_dir, int at_root) {
  for (size_t i = 0; i < sizeof k_exclude / sizeof k_exclude[0]; i++) {
    if (k_exclude[i].is_root_dir != is_dir) continue;
    if (at_root && strcmp(k_exclude[i].name, name) == 0) return 1;
  }
  if (!is_dir) {
    size_t n = strlen(name);
    if (n > 5 && strcmp(name + n - 5, ".ppkg") == 0) return 1;
    if (n > 4 && strcmp(name + n - 4, ".pbc") == 0) return 1;
  }
  return 0;
}

typedef struct {
  char **arcnames;
  char **srcpaths;
  int n, cap;
} PackList;

static void pack_list_free(PackList *l) {
  for (int i = 0; i < l->n; i++) {
    free(l->arcnames[i]);
    free(l->srcpaths[i]);
  }
  free(l->arcnames);
  free(l->srcpaths);
  memset(l, 0, sizeof *l);
}

static int pack_add(PackList *l, const char *arc, const char *src) {
  if (l->n == l->cap) {
    l->cap = l->cap ? l->cap * 2 : 32;
    l->arcnames = por_realloc(l->arcnames, (size_t)l->cap * sizeof(char *));
    l->srcpaths = por_realloc(l->srcpaths, (size_t)l->cap * sizeof(char *));
  }
  l->arcnames[l->n] = por_strdup(arc);
  l->srcpaths[l->n] = por_strdup(src);
  l->n++;
  return 0;
}

static int collect_pack(const char *root, const char *rel, PackList *out,
                        int *warned_symlink) {
  char abs[PATH_MAX];
  if (rel[0] == '\0')
    snprintf(abs, sizeof abs, "%s", root);
  else
    snprintf(abs, sizeof abs, "%s/%s", root, rel);
  DIR *d = opendir(abs);
  if (!d) return -1;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
      continue;
    int at_root = rel[0] == '\0';
    char child_rel[PATH_MAX + 512];
    if (rel[0] == '\0')
      snprintf(child_rel, sizeof child_rel, "%s", de->d_name);
    else
      snprintf(child_rel, sizeof child_rel, "%s/%s", rel, de->d_name);
    char child_abs[PATH_MAX + PATH_MAX + 512];
    snprintf(child_abs, sizeof child_abs, "%s/%s", root, child_rel);
    struct stat st;
    if (lstat(child_abs, &st) != 0) continue;
    if (S_ISLNK(st.st_mode)) {
      if (!*warned_symlink) {
        fprintf(stderr,
                "pooria: warning: symlinks are not packaged (skipped)\n");
        *warned_symlink = 1;
      }
      continue;
    }
    int is_dir = S_ISDIR(st.st_mode);
    if (pack_skip(de->d_name, is_dir, at_root)) continue;
    if (is_dir) {
      if (collect_pack(root, child_rel, out, warned_symlink) != 0) {
        closedir(d);
        return -1;
      }
    } else if (S_ISREG(st.st_mode)) {
      pack_add(out, child_rel, child_abs);
    }
  }
  closedir(d);
  return 0;
}

/* ------------------------------------------------------------- subprocess */

#ifdef _WIN32
#include <process.h>

/* Windows: no fork/exec. _spawnvp runs argv directly (no shell), which
 * preserves the no-shell guarantee of the POSIX path. */
static int run_argv(char *const argv[]) {
  intptr_t r = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);
  if (r < 0) return 127;
  return (int)r;
}

/* Like run_argv but guarantees GH_TOKEN in the child environment (from
 * GITHUB_TOKEN/POORIA_TOKEN when GH_TOKEN itself is not set). The token
 * is never placed on any argv and never printed. */
static int run_argv_with_gh_token(char *const argv[]) {
  const char *gh_tok = getenv("GH_TOKEN");
  if (!gh_tok || !gh_tok[0]) {
    const char *src = getenv("GITHUB_TOKEN");
    if (!src || !src[0]) src = getenv("POORIA_TOKEN");
    if (src && src[0]) {
      /* single-threaded CLI: set, spawn, restore. Empty == absent for
       * every reader in this codebase. */
      _putenv_s("GH_TOKEN", src);
      intptr_t r = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);
      _putenv_s("GH_TOKEN", "");
      if (r < 0) return 127;
      return (int)r;
    }
  }
  return run_argv(argv);
}
#else
/* Run argv (no shell). Returns exit status, or 127 when not found. */
static int run_argv(char *const argv[]) {
  pid_t pid = fork();
  if (pid < 0) return 127;
  if (pid == 0) {
    execvp(argv[0], argv);
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) return 127;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return 127;
}

/* Like run_argv but guarantees GH_TOKEN in the child environment (from
 * GITHUB_TOKEN/POORIA_TOKEN when GH_TOKEN itself is not set). The token is
 * never placed on any argv and never printed. */
static int run_argv_with_gh_token(char *const argv[]) {
  const char *gh_tok = getenv("GH_TOKEN");
  if (!gh_tok || !gh_tok[0]) {
    const char *src = getenv("GITHUB_TOKEN");
    if (!src || !src[0]) src = getenv("POORIA_TOKEN");
    if (src && src[0]) {
      pid_t pid = fork();
      if (pid < 0) return 127;
      if (pid == 0) {
        /* child-only environment; never visible in our argv or logs */
        setenv("GH_TOKEN", src, 1);
        execvp(argv[0], argv);
        _exit(127);
      }
      int status = 0;
      if (waitpid(pid, &status, 0) < 0) return 127;
      if (WIFEXITED(status)) return WEXITSTATUS(status);
      return 127;
    }
  }
  return run_argv(argv);
}

#endif /* _WIN32 */

static int gh_available(void) {
  char *av[] = {"gh", "--version", NULL};
  return run_argv(av) == 0;
}

static int gh_authenticated(void) {
  char *av[] = {"gh", "auth", "status", NULL};
  return run_argv(av) == 0;
}

/* ---------------------------------------------------------------- publish */

int pkg_publish(int upload, char *err, size_t errsz) {
  char *root = pkg_project_root(NULL);
  if (!root) {
    snprintf(err, errsz,
             "not a POORIA project (no pooria.json here or above)");
    return -1;
  }
  char *mpath = fs_join(root, "pooria.json");
  Manifest m;
  if (manifest_load(mpath, &m, err, errsz) != 0) {
    free(mpath);
    free(root);
    return -1;
  }
  free(mpath);

  if (!m.repository || !m.repository[0]) {
    snprintf(err, errsz,
             "pooria.json needs a 'repository' field "
             "(https://github.com/OWNER/REPO) to publish");
    goto fail;
  }
  char owner[128], repo[128];
  if (repo_url_parse(m.repository, owner, sizeof owner, repo, sizeof repo) !=
      0) {
    snprintf(err, errsz,
             "'repository' must look like https://github.com/OWNER/REPO");
    goto fail;
  }
  char *mainp = fs_join(root, m.main ? m.main : MANIFEST_DEFAULT_MAIN);
  if (!fs_is_file(mainp)) {
    snprintf(err, errsz, "entry module '%s' does not exist",
             m.main ? m.main : MANIFEST_DEFAULT_MAIN);
    free(mainp);
    goto fail;
  }
  /* validate the package for real: compile it */
  CompileSession cs;
  cs_init(&cs);
  char *cerr = NULL;
  Image *img = cs_compile_file(&cs, mainp, &cerr);
  free(mainp);
  if (!img) {
    fprintf(stderr, "pooria: package does not compile:\n");
    diags_print(&cs.errs, stderr);
    if (cerr) fprintf(stderr, "%s\n", cerr);
    cs_free(&cs);
    snprintf(err, errsz, "package validation failed");
    goto fail;
  }
  cs_free(&cs);

  /* pack every regular file (minus local state) */
  PackList pl;
  memset(&pl, 0, sizeof pl);
  int warned = 0;
  if (collect_pack(root, "", &pl, &warned) != 0) {
    pack_list_free(&pl);
    snprintf(err, errsz, "cannot enumerate package files");
    goto fail;
  }
  /* pooria.json must travel with the package */
  int has_manifest = 0;
  for (int i = 0; i < pl.n; i++)
    if (strcmp(pl.arcnames[i], "pooria.json") == 0) has_manifest = 1;
  if (!has_manifest) {
    pack_list_free(&pl);
    snprintf(err, errsz, "internal error: pooria.json not collected");
    goto fail;
  }

  char dist[PATH_MAX + 16];
  snprintf(dist, sizeof dist, "%s/dist", root);
  if (fs_mkdir_p(dist) != 0) {
    pack_list_free(&pl);
    snprintf(err, errsz, "cannot create dist/");
    goto fail;
  }
  char fname[300];
  snprintf(fname, sizeof fname, "%s-%s.ppkg", m.name, m.version);
  char out[PATH_MAX + 336];
  snprintf(out, sizeof out, "%s/%s", dist, fname);

  ZipInput *zi = por_calloc((size_t)(pl.n ? pl.n : 1), sizeof(ZipInput));
  for (int i = 0; i < pl.n; i++) {
    zi[i].arcname = pl.arcnames[i];
    zi[i].srcpath = pl.srcpaths[i];
  }
  int zrc = zip_pack(zi, pl.n, out, err, errsz);
  free(zi);
  pack_list_free(&pl);
  if (zrc != 0) goto fail;

  char hex[65];
  if (sha256_file(out, hex) != 0) {
    snprintf(err, errsz, "cannot hash %s", fname);
    goto fail;
  }
  char shapath[PATH_MAX + 344];
  snprintf(shapath, sizeof shapath, "%s.sha256", out);
  char shaline[400];
  int shalen = snprintf(shaline, sizeof shaline, "%s  %s\n", hex, fname);
  if (fs_write_file(shapath, shaline, (size_t)shalen) != 0) {
    snprintf(err, errsz, "cannot write %s.sha256", fname);
    goto fail;
  }

  /* release metadata */
  Json *rel = json_obj();
  char tag[300];
  snprintf(tag, sizeof tag, "%s-%s", m.name, m.version);
  json_obj_set(rel, "tag", json_str(tag));
  json_obj_set(rel, "name", json_str(m.name));
  json_obj_set(rel, "version", json_str(m.version));
  json_obj_set(rel, "sha256", json_str(hex));
  json_obj_set(rel, "artifact", json_str(fname));
  json_obj_set(rel, "repository", json_str(m.repository));
  json_obj_set(rel, "pooria", json_str(m.pooria ? m.pooria : ""));
  if (m.description) json_obj_set(rel, "description", json_str(m.description));
  if (m.license) json_obj_set(rel, "license", json_str(m.license));
  char *reltxt = json_dump(rel, 1);
  json_free(rel);
  char relpath[PATH_MAX + 32];
  snprintf(relpath, sizeof relpath, "%s/release.json", dist);
  if (fs_write_file(relpath, reltxt, strlen(reltxt)) != 0) {
    free(reltxt);
    snprintf(err, errsz, "cannot write dist/release.json");
    goto fail;
  }
  free(reltxt);

  long sz = fs_file_size(out);
  printf("validated %s %s\n", m.name, m.version);
  printf("wrote dist/%s (%ld bytes)\n", fname, sz);
  printf("sha256 %s\n", hex);
  printf("wrote dist/%s.sha256\n", fname);
  printf("wrote dist/release.json\n");

  if (upload) {
    if (!gh_available()) {
      snprintf(err, errsz,
               "--upload requires the GitHub CLI ('gh'); install it from "
               "https://cli.github.com and authenticate with 'gh auth login' "
               "(or set GH_TOKEN/GITHUB_TOKEN)");
      goto fail;
    }
    if (!gh_authenticated()) {
      snprintf(err, errsz,
               "not authenticated for publishing: run 'gh auth login' or set "
               "GH_TOKEN/GITHUB_TOKEN (the token is never logged)");
      goto fail;
    }
    char repo_full[300];
    snprintf(repo_full, sizeof repo_full, "%s/%s", owner, repo);
    char *av[] = {"gh",         "release", "create",  tag,
                  out,          "--repo",  repo_full, "--title",
                  tag,          "--notes",
                  m.description ? m.description : "", NULL};
    int st = run_argv_with_gh_token(av);
    if (st != 0) {
      snprintf(err, errsz,
               "gh release create failed (status %d; see its output above)",
               st);
      goto fail;
    }
    printf("uploaded to github.com/%s tag %s\n", repo_full, tag);
  } else {
    printf("not uploaded (pass --upload to publish to GitHub Releases)\n");
  }

  manifest_free(&m);
  free(root);
  return 0;

fail:
  manifest_free(&m);
  free(root);
  return -1;
}

/* --------------------------------------------------------------- validate */

static int nl_list_local(const char *dir, char ***out, int *n) {
  *out = NULL;
  *n = 0;
  DIR *d = opendir(dir);
  if (!d) return -1;
  int cap = 0;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
      continue;
    if (*n == cap) {
      cap = cap ? cap * 2 : 32;
      *out = por_realloc(*out, (size_t)cap * sizeof(char *));
    }
    (*out)[(*n)++] = por_strdup(de->d_name);
  }
  closedir(d);
  if (*n > 1) qsort(*out, (size_t)*n, sizeof(char *),
                    (int (*)(const void *, const void *))strcmp);
  return 0;
}

static int validate_registry_dir(const char *dir, int *problems) {
  char *ipath = fs_join(dir, "index.json");
  size_t ilen = 0;
  char *itxt = fs_read_file(ipath, &ilen);
  free(ipath);
  if (!itxt) {
    fprintf(stderr, "FAILED %s: registry directory has no index.json\n", dir);
    (*problems)++;
    return -1;
  }
  char e[512];
  if (reg_validate_index_text(itxt, ilen, e, sizeof e) != 0) {
    fprintf(stderr, "FAILED %s/index.json: %s\n", dir, e);
    (*problems)++;
    free(itxt);
    return -1;
  }
  free(itxt);
  printf("ok %s/index.json\n", dir);

  char *pkgs = fs_join(dir, "packages");
  char **names = NULL;
  int nn = 0;
  if (nl_list_local(pkgs, &names, &nn) == 0) {
    for (int i = 0; i < nn; i++) {
      char *pdir = fs_join(pkgs, names[i]);
      char *mp = fs_join(pdir, "package.json");
      size_t mlen = 0;
      char *mtxt = fs_read_file(mp, &mlen);
      if (mtxt) {
        if (reg_validate_package_meta_text(mtxt, mlen, names[i], e,
                                           sizeof e) != 0) {
          fprintf(stderr, "FAILED %s/package.json: %s\n", pdir, e);
          (*problems)++;
        } else {
          printf("ok %s/package.json\n", pdir);
        }
        free(mtxt);
      } else {
        fprintf(stderr, "FAILED %s: missing package.json\n", pdir);
        (*problems)++;
      }
      free(mp);
      char *vp = fs_join(pdir, "versions.json");
      size_t vlen = 0;
      char *vtxt = fs_read_file(vp, &vlen);
      if (vtxt) {
        if (reg_validate_versions_text(vtxt, vlen, names[i], e, sizeof e) !=
            0) {
          fprintf(stderr, "FAILED %s/versions.json: %s\n", pdir, e);
          (*problems)++;
        } else {
          printf("ok %s/versions.json\n", pdir);
        }
        free(vtxt);
      } else {
        fprintf(stderr, "FAILED %s: missing versions.json\n", pdir);
        (*problems)++;
      }
      free(vp);
      free(pdir);
    }
    for (int i = 0; i < nn; i++) free(names[i]);
    free(names);
  }
  free(pkgs);
  return 0;
}

static int validate_ppkg(const char *path, int *problems) {
  size_t len = 0;
  uint8_t *data = (uint8_t *)fs_read_file(path, &len);
  if (!data) {
    fprintf(stderr, "FAILED %s: cannot read\n", path);
    (*problems)++;
    return -1;
  }
  /* full structural + CRC validation happens on extraction into a
   * throwaway directory next to the archive */
  char tmp[PATH_MAX + 40];
  snprintf(tmp, sizeof tmp, "%s.validate-%ld", path, (long)getpid());
  fs_rm_rf(tmp);
  char e[512];
  int rc = zip_extract(data, len, tmp, e, sizeof e);
  free(data);
  if (rc != 0) {
    fprintf(stderr, "FAILED %s: %s\n", path, e);
    fs_rm_rf(tmp);
    (*problems)++;
    return -1;
  }
  char *mp = fs_join(tmp, "pooria.json");
  size_t mlen = 0;
  char *mtxt = fs_read_file(mp, &mlen);
  free(mp);
  if (!mtxt) {
    fprintf(stderr, "FAILED %s: archive has no pooria.json\n", path);
    fs_rm_rf(tmp);
    (*problems)++;
    return -1;
  }
  Manifest im;
  char merr[512];
  if (manifest_parse(mtxt, mlen, &im, merr, sizeof merr) != 0) {
    fprintf(stderr, "FAILED %s: invalid inner manifest: %s\n", path, merr);
    free(mtxt);
    fs_rm_rf(tmp);
    (*problems)++;
    return -1;
  }
  free(mtxt);
  printf("ok %s (%s %s)\n", path, im.name, im.version);
  manifest_free(&im);
  fs_rm_rf(tmp);
  return 0;
}

int pkg_validate_paths(char **paths, int npaths, char *err, size_t errsz) {
  int problems = 0;
  for (int i = 0; i < npaths; i++) {
    const char *p = paths[i];
    char e[512];
    if (fs_is_dir(p)) {
      char *idx = fs_join(p, "index.json");
      int is_registry = fs_exists(idx);
      free(idx);
      if (is_registry) {
        validate_registry_dir(p, &problems);
        continue;
      }
      char *mp = fs_join(p, "pooria.json");
      if (fs_exists(mp)) {
        Manifest m;
        if (manifest_load(mp, &m, e, sizeof e) != 0) {
          fprintf(stderr, "FAILED %s: %s\n", mp, e);
          problems++;
        } else {
          printf("ok %s\n", mp);
          manifest_free(&m);
        }
        free(mp);
        char *lp = fs_join(p, "pooria.lock");
        if (fs_exists(lp)) {
          Lockfile lk;
          if (lockfile_load(lp, &lk, e, sizeof e) != 0) {
            fprintf(stderr, "FAILED %s: %s\n", lp, e);
            problems++;
          } else {
            printf("ok %s (%d packages)\n", lp, lk.npkgs);
            lockfile_free(&lk);
          }
        }
        free(lp);
        continue;
      }
      free(mp);
      fprintf(stderr, "FAILED %s: nothing to validate (no pooria.json, "
                      "pooria.lock or index.json)\n",
              p);
      problems++;
      continue;
    }
    if (!fs_is_file(p)) {
      fprintf(stderr, "FAILED %s: not found\n", p);
      problems++;
      continue;
    }
    const char *base = strrchr(p, '/');
    base = base ? base + 1 : p;
    size_t plen = strlen(p);
    int rc = -1;
    if (strcmp(base, "pooria.json") == 0) {
      Manifest m;
      rc = manifest_load(p, &m, e, sizeof e);
      if (rc == 0) {
        printf("ok %s (%s %s)\n", p, m.name, m.version);
        manifest_free(&m);
      }
    } else if (strcmp(base, "pooria.lock") == 0) {
      Lockfile lk;
      rc = lockfile_load(p, &lk, e, sizeof e);
      if (rc == 0) {
        printf("ok %s (%d packages)\n", p, lk.npkgs);
        lockfile_free(&lk);
      }
    } else if (strcmp(base, "index.json") == 0) {
      size_t len = 0;
      char *txt = fs_read_file(p, &len);
      rc = txt ? reg_validate_index_text(txt, len, e, sizeof e) : -1;
      if (rc == 0) printf("ok %s\n", p);
      if (!txt) snprintf(e, sizeof e, "cannot read");
      free(txt);
    } else if (strcmp(base, "package.json") == 0 ||
               strcmp(base, "versions.json") == 0) {
      /* expected name = parent directory when under .../packages/<name>/ */
      const char *expected = NULL;
      char parent[PATH_MAX];
      snprintf(parent, sizeof parent, "%s", p);
      char *slash = strrchr(parent, '/');
      if (slash) {
        *slash = '\0';
        char *pslash = strrchr(parent, '/');
        const char *pname = pslash ? pslash + 1 : parent;
        const char *gslash = pslash ? strrchr(parent, '/') : NULL;
        const char *gname = gslash ? gslash + 1 : "";
        if (pslash && strcmp(gname, "packages") == 0) expected = pname;
      }
      size_t len = 0;
      char *txt = fs_read_file(p, &len);
      if (!txt) {
        snprintf(e, sizeof e, "cannot read");
        rc = -1;
      } else if (strcmp(base, "package.json") == 0) {
        rc = reg_validate_package_meta_text(txt, len, expected, e, sizeof e);
      } else {
        rc = reg_validate_versions_text(txt, len, expected, e, sizeof e);
      }
      if (rc == 0) printf("ok %s\n", p);
      free(txt);
    } else if (plen > 5 && strcmp(p + plen - 5, ".ppkg") == 0) {
      rc = validate_ppkg(p, &problems);
      continue; /* validate_ppkg already reported */
    } else {
      snprintf(e, sizeof e,
               "unsupported file for validation (expected pooria.json, "
               "pooria.lock, index.json, package.json, versions.json or a "
               ".ppkg archive)");
      rc = -1;
    }
    if (rc != 0) {
      fprintf(stderr, "FAILED %s: %s\n", p, e);
      problems++;
    }
  }
  if (problems) {
    snprintf(err, errsz, "%d validation problem(s)", problems);
    return -1;
  }
  printf("all %d path(s) valid\n", npaths);
  return 0;
}
