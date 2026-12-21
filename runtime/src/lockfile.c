#include "lockfile.h"
#include "common.h"
#include "json.h"
#include "fs.h"

#include <stdio.h>

void lockfile_init(Lockfile *lk) {
  memset(lk, 0, sizeof *lk);
  lk->lockfile_version = LOCKFILE_VERSION;
}

static void lockpkg_clear(LockPkg *p) {
  free(p->name);
  free(p->version);
  free(p->resolved);
  free(p->artifact);
  free(p->sha256);
  for (int i = 0; i < p->ndeps; i++) {
    free(p->dep_names[i]);
    free(p->dep_ranges[i]);
  }
  free(p->dep_names);
  free(p->dep_ranges);
  memset(p, 0, sizeof *p);
}

void lockfile_free(Lockfile *lk) {
  if (!lk) return;
  free(lk->registry);
  for (int i = 0; i < lk->npkgs; i++) lockpkg_clear(&lk->pkgs[i]);
  free(lk->pkgs);
  memset(lk, 0, sizeof *lk);
}

const LockPkg *lockfile_get(const Lockfile *lk, const char *name) {
  if (!lk || !name) return NULL;
  for (int i = 0; i < lk->npkgs; i++)
    if (strcmp(lk->pkgs[i].name, name) == 0) return &lk->pkgs[i];
  return NULL;
}

void lockfile_set(Lockfile *lk, const char *name, const char *version,
                  const char *resolved, const char *artifact,
                  const char *sha256, char **dep_names, char **dep_ranges,
                  int ndeps) {
  LockPkg *slot = NULL;
  for (int i = 0; i < lk->npkgs; i++) {
    if (strcmp(lk->pkgs[i].name, name) == 0) {
      slot = &lk->pkgs[i];
      break;
    }
  }
  int fresh = 0;
  if (!slot) {
    lk->pkgs = por_realloc(lk->pkgs, sizeof(LockPkg) * (size_t)(lk->npkgs + 1));
    slot = &lk->pkgs[lk->npkgs++];
    memset(slot, 0, sizeof *slot);
    fresh = 1;
  } else {
    lockpkg_clear(slot);
  }
  /* fill BEFORE any sorting: the sort below compares slot->name */
  slot->name = por_strdup(name);
  slot->version = por_strdup(version ? version : "");
  slot->resolved = por_strdup(resolved ? resolved : "");
  slot->artifact = por_strdup(artifact ? artifact : "");
  slot->sha256 = por_strdup(sha256 ? sha256 : "");
  slot->ndeps = ndeps;
  if (ndeps > 0) {
    slot->dep_names = por_calloc((size_t)ndeps, sizeof(char *));
    slot->dep_ranges = por_calloc((size_t)ndeps, sizeof(char *));
    for (int i = 0; i < ndeps; i++) {
      slot->dep_names[i] = por_strdup(dep_names[i]);
      slot->dep_ranges[i] = por_strdup(dep_ranges[i]);
    }
  }
  if (fresh) {
    /* keep sorted by name (slot follows the element through swaps) */
    for (int i = lk->npkgs - 1; i > 0; i--) {
      if (strcmp(lk->pkgs[i].name, lk->pkgs[i - 1].name) < 0) {
        LockPkg t = lk->pkgs[i];
        lk->pkgs[i] = lk->pkgs[i - 1];
        lk->pkgs[i - 1] = t;
        slot = &lk->pkgs[i - 1];
      } else {
        break;
      }
    }
  }
}

int lockfile_load(const char *path, Lockfile *out, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  lockfile_init(out);
  size_t len = 0;
  char *text = fs_read_file(path, &len);
  if (!text) {
    snprintf(err, errsz, "cannot read '%s'", path);
    return -1;
  }
  char jerr[160];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  free(text);
  if (!j) {
    snprintf(err, errsz, "%s: invalid JSON: %s", path, jerr);
    return -1;
  }
  int rc = -1;
  if (j->kind != JSON_OBJ) {
    snprintf(err, errsz, "%s: lockfile must be a JSON object", path);
    goto done;
  }
  double ver = json_get_num(j, "lockfileVersion", -1);
  if (ver != (double)LOCKFILE_VERSION) {
    snprintf(err, errsz, "%s: unsupported lockfileVersion %.0f (want %d)",
             path, ver, LOCKFILE_VERSION);
    goto done;
  }
  out->lockfile_version = (int)ver;
  const char *reg = json_get_str(j, "registry", "");
  out->registry = por_strdup(reg);
  Json *arr = json_obj_get(j, "packages");
  if (arr && arr->kind != JSON_ARR) {
    snprintf(err, errsz, "%s: 'packages' must be an array", path);
    goto done;
  }
  if (arr) {
    out->pkgs = por_calloc(arr->u.arr.len ? (size_t)arr->u.arr.len : 1, sizeof(LockPkg));
    for (int i = 0; i < arr->u.arr.len; i++) {
      Json *e = arr->u.arr.items[i];
      if (!e || e->kind != JSON_OBJ) {
        snprintf(err, errsz, "%s: packages[%d] must be an object", path, i);
        goto done;
      }
      const char *name = json_get_str(e, "name", NULL);
      const char *version = json_get_str(e, "version", NULL);
      const char *sha = json_get_str(e, "sha256", NULL);
      if (!name || !version || !sha) {
        snprintf(err, errsz, "%s: packages[%d] needs name, version and sha256",
                 path, i);
        goto done;
      }
      int hex_ok = strlen(sha) == 64;
      for (int h = 0; hex_ok && h < 64; h++) {
        char c = sha[h];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) hex_ok = 0;
      }
      if (!hex_ok) {
        snprintf(err, errsz, "%s: package '%s' has a malformed sha256", path, name);
        goto done;
      }
      LockPkg *p = &out->pkgs[out->npkgs++];
      memset(p, 0, sizeof *p);
      p->name = por_strdup(name);
      p->version = por_strdup(version);
      p->resolved = por_strdup(json_get_str(e, "resolved", ""));
      p->artifact = por_strdup(json_get_str(e, "artifact", ""));
      p->sha256 = por_strdup(sha);
      Json *deps = json_obj_get(e, "dependencies");
      if (deps) {
        if (deps->kind != JSON_OBJ) {
          snprintf(err, errsz, "%s: package '%s' dependencies must be an object",
                   path, name);
          goto done;
        }
        p->ndeps = deps->u.obj.len;
        p->dep_names = por_calloc(deps->u.obj.len ? (size_t)deps->u.obj.len : 1,
                                  sizeof(char *));
        p->dep_ranges = por_calloc(deps->u.obj.len ? (size_t)deps->u.obj.len : 1,
                                   sizeof(char *));
        for (int k = 0; k < deps->u.obj.len; k++) {
          Json *dv = deps->u.obj.vals[k];
          if (!dv || dv->kind != JSON_STR) {
            snprintf(err, errsz, "%s: package '%s' dependency ranges must be strings",
                     path, name);
            goto done;
          }
          p->dep_names[k] = por_strdup(deps->u.obj.keys[k]);
          p->dep_ranges[k] = por_strdup(dv->u.str);
        }
      }
    }
  }
  rc = 0;
done:
  if (rc != 0) lockfile_free(out);
  json_free(j);
  return rc;
}

int lockfile_save(const Lockfile *lk, const char *path) {
  Json *j = json_obj();
  json_obj_set(j, "lockfileVersion", json_num(LOCKFILE_VERSION));
  json_obj_set(j, "registry", json_str(lk->registry ? lk->registry : ""));
  Json *arr = json_arr();
  for (int i = 0; i < lk->npkgs; i++) {
    const LockPkg *p = &lk->pkgs[i];
    Json *e = json_obj();
    json_obj_set(e, "name", json_str(p->name));
    json_obj_set(e, "version", json_str(p->version));
    json_obj_set(e, "resolved", json_str(p->resolved ? p->resolved : ""));
    json_obj_set(e, "artifact", json_str(p->artifact ? p->artifact : ""));
    json_obj_set(e, "sha256", json_str(p->sha256 ? p->sha256 : ""));
    if (p->ndeps) {
      Json *d = json_obj();
      for (int k = 0; k < p->ndeps; k++)
        json_obj_set(d, p->dep_names[k], json_str(p->dep_ranges[k]));
      json_obj_set(e, "dependencies", d);
    }
    json_arr_push(arr, e);
  }
  json_obj_set(j, "packages", arr);
  char *text = json_dump(j, 1);
  json_free(j);
  if (!text) return -1;
  int rc = fs_write_file(path, text, strlen(text));
  free(text);
  return rc;
}
