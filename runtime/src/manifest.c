#include "manifest.h"
#include "common.h"
#include "json.h"
#include "semver.h"
#include "fs.h"

#include <stdio.h>

int pkg_name_valid(const char *name) {
  if (!name) return 0;
  size_t n = strlen(name);
  if (n == 0 || n > 64) return 0;
  char c0 = name[0], c1 = name[n - 1];
  if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return 0;
  if (!((c1 >= 'a' && c1 <= 'z') || (c1 >= '0' && c1 <= '9'))) return 0;
  for (size_t i = 0; i < n; i++) {
    char c = name[i];
    int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
             c == '.' || c == '-' || c == '_';
    if (!ok) return 0;
  }
  /* no consecutive dots/underscores that hide path tricks */
  if (strstr(name, "..") || strstr(name, "__")) return 0;
  return 1;
}

static int path_field_valid(const char *p) {
  if (!p || !*p) return 0;
  if (p[0] == '/' || p[0] == '\\') return 0;
  if (p[1] == ':' || (p[0] && p[1] == ':')) return 0; /* drive letter */
  for (const char *q = p; *q; q++)
    if ((unsigned char)*q < 0x20) return 0;
  /* no ".." component */
  const char *s = p;
  while (*s) {
    const char *e = s;
    while (*e && *e != '/' && *e != '\\') e++;
    size_t len = (size_t)(e - s);
    if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
    s = (*e) ? e + 1 : e;
  }
  return 1;
}

int repo_url_parse(const char *url, char *owner, size_t owner_sz,
                   char *repo, size_t repo_sz) {
  if (!url) return -1;
  const char *p = url;
  const char *prefixes[] = {"https://github.com/", "http://github.com/",
                            "git@github.com:", "github.com/", NULL};
  const char *hit = NULL;
  for (int i = 0; prefixes[i]; i++) {
    size_t n = strlen(prefixes[i]);
    if (strncmp(p, prefixes[i], n) == 0) { hit = prefixes[i]; p += n; break; }
  }
  if (!hit) return -1;
  const char *slash = strchr(p, '/');
  if (!slash || slash == p) return -1;
  size_t ol = (size_t)(slash - p);
  const char *rp = slash + 1;
  const char *end = rp + strlen(rp);
  if (end > rp && end[-1] == '/') end--;
  size_t rl = (size_t)(end - rp);
  if (rl > 4 && strncmp(end - 4, ".git", 4) == 0) rl -= 4;
  if (ol == 0 || ol >= owner_sz || rl == 0 || rl >= repo_sz) return -1;
  /* strip any trailing path after the repo name */
  const char *more = strchr(rp, '/');
  if (more && (size_t)(more - rp) < rl) rl = (size_t)(more - rp);
  memcpy(owner, p, ol); owner[ol] = 0;
  memcpy(repo, rp, rl); repo[rl] = 0;
  for (size_t i = 0; i < ol; i++) {
    char c = owner[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
      return -1;
  }
  for (size_t i = 0; i < rl; i++) {
    char c = repo[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
      return -1;
  }
  return 0;
}

static int str_array(Json *arr, char ***out, int *n, const char *what,
                     char *err, size_t errsz) {
  *out = NULL;
  *n = 0;
  if (!arr) return 0;
  if (arr->kind != JSON_ARR) {
    snprintf(err, errsz, "'%s' must be an array of strings", what);
    return -1;
  }
  char **v = por_calloc((size_t)arr->u.arr.len ? (size_t)arr->u.arr.len : 1, sizeof(char *));
  for (int i = 0; i < arr->u.arr.len; i++) {
    Json *e = arr->u.arr.items[i];
    if (!e || e->kind != JSON_STR) {
      snprintf(err, errsz, "'%s[%d]' must be a string", what, i);
      for (int k = 0; k < i; k++) free(v[k]);
      free(v);
      return -1;
    }
    v[i] = por_strdup(e->u.str);
  }
  *out = v;
  *n = arr->u.arr.len;
  return 0;
}

int manifest_parse(const char *text, size_t len, Manifest *out,
                   char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  memset(out, 0, sizeof *out);
  char jerr[160];
  Json *j = json_parse(text, len, jerr, sizeof jerr);
  if (!j) {
    snprintf(err, errsz, "invalid JSON: %s", jerr);
    return -1;
  }
  if (j->kind != JSON_OBJ) {
    snprintf(err, errsz, "manifest must be a JSON object");
    json_free(j);
    return -1;
  }

  int rc = -1;
  const char *name = json_get_str(j, "name", NULL);
  const char *version = json_get_str(j, "version", NULL);
  if (!name || !*name) {
    snprintf(err, errsz, "missing required field 'name'");
    goto done;
  }
  if (!pkg_name_valid(name)) {
    snprintf(err, errsz,
             "invalid package name '%s' (lowercase letters, digits, '.', "
             "'_', '-'; must start and end with a letter or digit; max 64)",
             name);
    goto done;
  }
  if (!version || !*version) {
    snprintf(err, errsz, "missing required field 'version'");
    goto done;
  }
  SemVer sv;
  if (semver_parse(version, &sv) != 0 || sv.pre[0]) {
    snprintf(err, errsz,
             "invalid 'version' '%s' (expected MAJOR.MINOR.PATCH)", version);
    goto done;
  }

  /* known optional string fields: type-checked, unknown fields tolerated */
  const char *opt_str[] = {"description", "license", "repository", "main",
                           "pooria", "registry", NULL};
  for (int i = 0; opt_str[i]; i++) {
    Json *v = json_obj_get(j, opt_str[i]);
    if (v && v->kind != JSON_STR) {
      snprintf(err, errsz, "field '%s' must be a string", opt_str[i]);
      goto done;
    }
  }

  const char *mainp = json_get_str(j, "main", NULL);
  if (mainp && !path_field_valid(mainp)) {
    snprintf(err, errsz, "field 'main' must be a relative path inside the package");
    goto done;
  }
  const char *reg = json_get_str(j, "registry", NULL);
  if (reg && !*reg) {
    snprintf(err, errsz, "field 'registry' must not be empty");
    goto done;
  }
  const char *pooria = json_get_str(j, "pooria", NULL);
  if (pooria && ver_range_valid(pooria, jerr, sizeof jerr) != 0) {
    snprintf(err, errsz, "invalid 'pooria' range: %s", jerr);
    goto done;
  }

  out->name = por_strdup(name);
  out->version = por_strdup(version);
  out->description = por_strdup(json_get_str(j, "description", ""));
  out->license = por_strdup(json_get_str(j, "license", ""));
  out->repository = por_strdup(json_get_str(j, "repository", ""));
  out->main = por_strdup(mainp ? mainp : MANIFEST_DEFAULT_MAIN);
  out->pooria = por_strdup(pooria ? pooria : MANIFEST_DEFAULT_POORIA);
  out->registry = por_strdup(reg ? reg : "");
  if (str_array(json_obj_get(j, "authors"), &out->authors, &out->nauthors,
                "authors", err, errsz) != 0)
    goto done;
  if (str_array(json_obj_get(j, "keywords"), &out->keywords, &out->nkeywords,
                "keywords", err, errsz) != 0)
    goto done;

  Json *deps = json_obj_get(j, "dependencies");
  if (deps) {
    if (deps->kind != JSON_OBJ) {
      snprintf(err, errsz, "'dependencies' must be an object of {name: range}");
      goto done;
    }
    out->deps = por_calloc(deps->u.obj.len ? (size_t)deps->u.obj.len : 1,
                           sizeof(ManifestDep));
    for (int i = 0; i < deps->u.obj.len; i++) {
      const char *dn = deps->u.obj.keys[i];
      Json *dv = deps->u.obj.vals[i];
      if (!pkg_name_valid(dn)) {
        snprintf(err, errsz, "invalid dependency name '%s'", dn);
        goto done;
      }
      if (!dv || dv->kind != JSON_STR) {
        snprintf(err, errsz, "dependency '%s' must be a version range string", dn);
        goto done;
      }
      if (ver_range_valid(dv->u.str, jerr, sizeof jerr) != 0) {
        snprintf(err, errsz, "dependency '%s': invalid range '%s': %s",
                 dn, dv->u.str, jerr);
        goto done;
      }
      out->deps[out->ndeps].name = por_strdup(dn);
      out->deps[out->ndeps].range = por_strdup(dv->u.str);
      out->ndeps++;
    }
  }
  rc = 0;
done:
  if (rc != 0) manifest_free(out);
  json_free(j);
  return rc;
}

void manifest_free(Manifest *m) {
  if (!m) return;
  free(m->name);
  free(m->version);
  free(m->description);
  free(m->license);
  free(m->repository);
  free(m->main);
  free(m->pooria);
  free(m->registry);
  for (int i = 0; i < m->nauthors; i++) free(m->authors[i]);
  free(m->authors);
  for (int i = 0; i < m->nkeywords; i++) free(m->keywords[i]);
  free(m->keywords);
  for (int i = 0; i < m->ndeps; i++) {
    free(m->deps[i].name);
    free(m->deps[i].range);
  }
  free(m->deps);
  memset(m, 0, sizeof *m);
}

int manifest_load(const char *path, Manifest *out, char *err, size_t errsz) {
  size_t len = 0;
  char *text = fs_read_file(path, &len);
  if (!text) {
    snprintf(err, errsz, "cannot read '%s'", path);
    return -1;
  }
  int rc = manifest_parse(text, len, out, err, errsz);
  free(text);
  if (rc != 0 && err && errsz) {
    /* prepend path for context, keeping the precise inner message */
    char inner[256];
    snprintf(inner, sizeof inner, "%s", err);
    snprintf(err, errsz, "%s: %s", path, inner);
  }
  return rc;
}

int manifest_save(const Manifest *m, const char *path) {
  Json *j = json_obj();
  json_obj_set(j, "name", json_str(m->name));
  json_obj_set(j, "version", json_str(m->version));
  if (m->description && *m->description)
    json_obj_set(j, "description", json_str(m->description));
  if (m->license && *m->license)
    json_obj_set(j, "license", json_str(m->license));
  if (m->repository && *m->repository)
    json_obj_set(j, "repository", json_str(m->repository));
  json_obj_set(j, "main", json_str(m->main ? m->main : MANIFEST_DEFAULT_MAIN));
  json_obj_set(j, "pooria", json_str(m->pooria ? m->pooria : MANIFEST_DEFAULT_POORIA));
  if (m->registry && *m->registry)
    json_obj_set(j, "registry", json_str(m->registry));
  if (m->nauthors) {
    Json *a = json_arr();
    for (int i = 0; i < m->nauthors; i++) json_arr_push(a, json_str(m->authors[i]));
    json_obj_set(j, "authors", a);
  }
  if (m->ndeps) {
    Json *d = json_obj();
    /* stable order: sort names */
    for (int i = 0; i < m->ndeps; i++)
      for (int k = i + 1; k < m->ndeps; k++)
        if (strcmp(m->deps[k].name, m->deps[i].name) < 0) {
          ManifestDep t = m->deps[i];
          m->deps[i] = m->deps[k];
          m->deps[k] = t;
        }
    for (int i = 0; i < m->ndeps; i++)
      json_obj_set(d, m->deps[i].name, json_str(m->deps[i].range));
    json_obj_set(j, "dependencies", d);
  }
  if (m->nkeywords) {
    Json *a = json_arr();
    for (int i = 0; i < m->nkeywords; i++) json_arr_push(a, json_str(m->keywords[i]));
    json_obj_set(j, "keywords", a);
  }
  char *text = json_dump(j, 1);
  json_free(j);
  if (!text) return -1;
  int rc = fs_write_file(path, text, strlen(text));
  free(text);
  return rc;
}
