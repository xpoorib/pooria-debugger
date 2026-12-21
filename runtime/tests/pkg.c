/* POORIA package-manager unit tests: sha256, JSON, semver, manifest,
 * lockfile, zip hardening, resolver, file:// registry, module bridge.
 * No network and no real credentials are ever used. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "portable.h"

#include "common.h"
#include "fs.h"
#include "json.h"
#include "lockfile.h"
#include "manifest.h"
#include "pkgman.h"
#include "registry.h"
#include "resolver.h"
#include "semver.h"
#include "sha256.h"
#include "zip.h"

static int failures = 0, checks = 0;

#define CHECK(cond, ...)                                     \
  do {                                                       \
    checks++;                                                \
    if (!(cond)) {                                           \
      failures++;                                            \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);            \
      printf(__VA_ARGS__);                                   \
      printf("\n");                                          \
    }                                                        \
  } while (0)

/* mkdtemp is POSIX-only; this does the same job portably: pick a unique
 * name under the platform temp root and mkdir it. The temp root honors
 * TMPDIR/TEMP/TMP so native Windows builds and the MSYS2 shell agree on
 * one location. */
static char *mktmp(const char *tag) {
  /* candidate roots, in order; the first one that can actually create a
   * directory wins (MSYS2 may export a POSIX TMPDIR the native CRT
   * cannot use, so usability — not just presence — decides) */
  const char *roots[4];
  int nroots = 0;
  const char *e;
  if ((e = getenv("TMPDIR")) && *e) roots[nroots++] = e;
  if ((e = getenv("TEMP")) && *e) roots[nroots++] = e;
  if ((e = getenv("TMP")) && *e) roots[nroots++] = e;
  roots[nroots++] = "/tmp";
  static unsigned seq;
  char tmpl[512];
  char root[512];
  for (int r = 0; r < nroots; r++) {
    /* forward slashes: the Windows CRT accepts them everywhere, and the
     * paths also land in file:// URLs embedded in JSON fixtures, where
     * backslashes would be invalid escapes */
    snprintf(root, sizeof root, "%s", roots[r]);
    for (char *q = root; *q; q++) if (*q == '\\') *q = '/';
    int usable = 1;
    for (int t = 0; t < 1000; t++) {
      snprintf(tmpl, sizeof tmpl, "%s/por-%s-%u", root, tag, seq++);
      if (mkdir(tmpl, 0700) == 0) return por_strdup(tmpl);
      if (errno != EEXIST) { usable = 0; break; }
    }
    (void)usable;
  }
  perror("mktmp");
  exit(2);
}

/* ---- sha256 ----------------------------------------------------------- */

static void test_sha256(void) {
  char hex[65];
  sha256_hex("", 0, hex);
  CHECK(strcmp(hex,
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852"
               "b855") == 0,
        "sha256 empty: %s", hex);
  sha256_hex("abc", 3, hex);
  CHECK(strcmp(hex,
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f200"
               "15ad") == 0,
        "sha256 abc: %s", hex);
  /* streaming equals one-shot */
  Sha256Ctx c;
  sha256_init(&c);
  sha256_update(&c, "a", 1);
  sha256_update(&c, "bc", 2);
  char hex2[65];
  sha256_final(&c, hex2);
  CHECK(strcmp(hex, hex2) == 0, "streaming mismatch");
}

/* ---- json ------------------------------------------------------------- */

static void test_json(void) {
  char err[256];
  const char *doc =
      "{\"a\": 1, \"b\": [true, \"x\"], \"c\": {\"d\": null}}";
  Json *j = json_parse(doc, strlen(doc), err, sizeof err);
  CHECK(j != NULL, "parse failed: %s", err);
  if (j) {
    CHECK(j->kind == JSON_OBJ, "root kind");
    CHECK(json_get_num(j, "a", 0) == 1, "a");
    Json *b = json_obj_get(j, "b");
    CHECK(b && b->kind == JSON_ARR && b->u.arr.len == 2, "b array");
    CHECK(json_get_str(j, "missing", "def") &&
              strcmp(json_get_str(j, "missing", "def"), "def") == 0,
          "default");
    char *dump = json_dump(j, 1);
    Json *j2 = json_parse(dump, strlen(dump), err, sizeof err);
    CHECK(j2 != NULL, "reparse: %s", err);
    if (j2) json_free(j2);
    free(dump);
    json_free(j);
  }
  CHECK(json_parse("{", 1, err, sizeof err) == NULL, "truncated accepted");
  CHECK(json_parse("{\"a\":}", 6, err, sizeof err) == NULL, "junk accepted");
}

/* ---- semver ------------------------------------------------------------ */

static void test_semver(void) {
  SemVer v;
  CHECK(semver_parse("1.2.3", &v) == 0 && v.major == 1 && v.minor == 2 &&
            v.patch == 3 && v.pre[0] == '\0',
        "parse 1.2.3");
  CHECK(semver_parse("1.2.3-beta.1", &v) == 0 &&
            strcmp(v.pre, "beta.1") == 0,
        "parse pre");
  CHECK(semver_parse("1.2", &v) != 0, "short accepted");
  CHECK(semver_parse("v1.2.3", &v) != 0, "v prefix accepted");
  SemVer a, b;
  semver_parse("1.0.0", &a);
  semver_parse("1.0.1", &b);
  CHECK(semver_cmp(&a, &b) < 0, "cmp order");
  semver_parse("1.0.0-alpha", &a);
  semver_parse("1.0.0", &b);
  CHECK(semver_cmp(&a, &b) < 0, "prerelease < release");

  struct { const char *range, *ver; int want; } cases[] = {
      {"", "1.2.3", 1},          {"*", "9.9.9", 1},
      {"1.2.3", "1.2.3", 1},     {"1.2.3", "1.2.4", 0},
      {"=1.2.3", "1.2.3", 1},    {"^1.2.3", "1.9.0", 1},
      {"^1.2.3", "2.0.0", 0},    {"^0.2.3", "0.2.9", 1},
      {"^0.2.3", "0.3.0", 0},    {"~1.2.3", "1.2.9", 1},
      {"~1.2.3", "1.3.0", 0},    {">=1.0.0 <2.0.0", "1.5.0", 1},
      {">=1.0.0 <2.0.0", "2.0.0", 0},
      {"1.2", "1.2.9", 1},       {"1.2", "1.3.0", 0},
      {"1", "1.7.0", 1},         {"1", "2.0.0", 0},
      {"1.0.0 || 2.0.0", "2.0.0", 1},
      {"^1.0.0", "1.0.0-rc.1", 0}, /* prerelease not allowed by default */
      {"^1.0.0-rc.1", "1.0.0-rc.2", 1},
      {"^1.0.0-rc.1", "1.0.0", 1},
  };
  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    int got = ver_range_match(cases[i].range, cases[i].ver);
    CHECK(got == cases[i].want, "range '%s' vs '%s': got %d want %d",
          cases[i].range, cases[i].ver, got, cases[i].want);
  }
  char err[256];
  CHECK(ver_range_valid("^1.2.3", err, sizeof err) == 0, "valid range");
  CHECK(ver_range_valid(">=x.y", err, sizeof err) != 0, "garbage accepted");
  CHECK(ver_range_valid("^^1", err, sizeof err) != 0, "^^1 accepted");
}

/* ---- manifest ---------------------------------------------------------- */

static void test_manifest(void) {
  char err[512];
  const char *good =
      "{\"name\": \"hello-pkg\", \"version\": \"1.2.3\","
      " \"description\": \"d\", \"license\": \"MIT\","
      " \"repository\": \"https://github.com/o/r\","
      " \"main\": \"src/main.pooria\", \"pooria\": \">=0.1.0\","
      " \"dependencies\": {\"other\": \"^1.0.0\"},"
      " \"unknownField\": 42}";
  Manifest m;
  CHECK(manifest_parse(good, strlen(good), &m, err, sizeof err) == 0,
        "good manifest: %s", err);
  CHECK(strcmp(m.name, "hello-pkg") == 0, "name");
  CHECK(strcmp(m.version, "1.2.3") == 0, "version");
  CHECK(m.ndeps == 1 && strcmp(m.deps[0].name, "other") == 0 &&
            strcmp(m.deps[0].range, "^1.0.0") == 0,
        "deps");
  CHECK(m.repository && repo_url_parse(m.repository, NULL, 0, NULL, 0) != -2,
        "repository parsed");
  manifest_free(&m);

  struct { const char *json, *needle; } bad[] = {
      {"{\"version\": \"1.0.0\"}", "name"},
      {"{\"name\": \"x\"}", "version"},
      {"{\"name\": \"UPPER\", \"version\": \"1.0.0\"}", "name"},
      {"{\"name\": \"a..b\", \"version\": \"1.0.0\"}", "name"},
      {"{\"name\": \"x\", \"version\": \"1.0\"}", "version"},
      {"{\"name\": \"x\", \"version\": \"v1.0.0\"}", "version"},
      {"{\"name\": \"x\", \"version\": \"1.0.0\", \"main\": \"../evil\"}",
       "main"},
      {"{\"name\": \"x\", \"version\": \"1.0.0\", \"main\": \"/abs\"}",
       "main"},
      {"{\"name\": \"x\", \"version\": \"1.0.0\","
       " \"dependencies\": {\"y\": \"not-a-range\"}}",
       "range"},
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    Manifest bm;
    int rc = manifest_parse(bad[i].json, strlen(bad[i].json), &bm, err,
                            sizeof err);
    CHECK(rc != 0, "accepted bad manifest #%zu (%s)", i, bad[i].json);
    if (rc == 0) manifest_free(&bm);
    else
      CHECK(strstr(err, bad[i].needle) != NULL,
            "bad manifest #%zu: err '%s' lacks '%s'", i, err, bad[i].needle);
  }
  char owner[64], repo[64];
  CHECK(repo_url_parse("https://github.com/o/r.git", owner, sizeof owner,
                       repo, sizeof repo) == 0 &&
            strcmp(owner, "o") == 0 && strcmp(repo, "r") == 0,
        "repo url parse");
  CHECK(repo_url_parse("https://gitlab.com/o/r", owner, sizeof owner, repo,
                       sizeof repo) != 0,
        "non-github repository accepted");
  CHECK(pkg_name_valid("a-b_c.9"), "valid name rejected");
  CHECK(!pkg_name_valid("A"), "uppercase accepted");
  CHECK(!pkg_name_valid("-x"), "leading dash accepted");
  CHECK(!pkg_name_valid("x-"), "trailing dash accepted");
  CHECK(!pkg_name_valid(""), "empty accepted");
  CHECK(!pkg_name_valid("toolongname-toolongname-toolongname-toolongname-"
                        "toolongname-toolongname"),
        "64+ name accepted");
}

/* ---- lockfile ---------------------------------------------------------- */

static void test_lockfile(void) {
  char *dir = mktmp("lock");
  char path[512];
  snprintf(path, sizeof path, "%s/pooria.lock", dir);

  Lockfile lk;
  lockfile_init(&lk);
  lk.registry = por_strdup("https://example.test/reg");
  char dn1[] = {"dep"}, dr1[] = {"^1.0.0"};
  char *dn[] = {dn1}, *dr[] = {dr1};
  lockfile_set(&lk, "b", "2.0.0", "https://github.com/o/b",
               "https://example.test/b.ppkg",
               "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
               NULL, NULL, 0);
  lockfile_set(&lk, "a", "1.0.0", "https://github.com/o/a",
               "https://example.test/a.ppkg",
               "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
               dn, dr, 1);
  CHECK(lockfile_save(&lk, path) == 0, "save");
  lockfile_free(&lk);

  Lockfile back;
  char err[256];
  CHECK(lockfile_load(path, &back, err, sizeof err) == 0, "load: %s", err);
  CHECK(back.npkgs == 2, "count %d", back.npkgs);
  CHECK(strcmp(back.pkgs[0].name, "a") == 0, "sorted: %s", back.pkgs[0].name);
  const LockPkg *a = lockfile_get(&back, "a");
  CHECK(a && strcmp(a->version, "1.0.0") == 0, "get a");
  CHECK(a && a->ndeps == 1 && strcmp(a->dep_names[0], "dep") == 0,
        "dep snapshot");
  CHECK(lockfile_get(&back, "zz") == NULL, "missing get");
  CHECK(back.registry && strcmp(back.registry, "https://example.test/reg") == 0,
        "registry identity");
  lockfile_free(&back);

  /* a corrupted checksum must be rejected */
  char *txt = fs_read_file(path, NULL);
  CHECK(txt != NULL, "read back");
  if (txt) {
    char *p = strstr(txt, "aaaa");
    CHECK(p != NULL, "sha present");
    if (p) p[0] = 'z';
    fs_write_file(path, txt, strlen(txt));
    free(txt);
    Lockfile bad;
    CHECK(lockfile_load(path, &bad, err, sizeof err) != 0,
          "corrupt sha accepted");
    lockfile_free(&bad);
  }
  /* wrong lockfileVersion must be rejected */
  fs_write_file(path, "{\"lockfileVersion\": 99, \"packages\": []}", 38);
  Lockfile bad2;
  CHECK(lockfile_load(path, &bad2, err, sizeof err) != 0,
        "lockfileVersion 99 accepted");
  lockfile_free(&bad2);

  fs_rm_rf(dir);
  free(dir);
}

/* ---- zip --------------------------------------------------------------- */

static void test_zip(void) {
  CHECK(zip_path_safe("src/main.pooria"), "plain path");
  CHECK(zip_path_safe("a/b/c.txt"), "nested path");
  CHECK(!zip_path_safe("../escape"), "traversal");
  CHECK(!zip_path_safe("a/../../b"), "inner traversal");
  CHECK(!zip_path_safe("/abs"), "absolute");
  CHECK(!zip_path_safe("C:/win"), "drive letter");
  CHECK(!zip_path_safe("c:\\win"), "drive backslash");
  CHECK(!zip_path_safe("a\\b"), "backslash separator");
  CHECK(!zip_path_safe(""), "empty");

  char *dir = mktmp("zip");
  char src1[512], src2[512], arc[512];
  snprintf(src1, sizeof src1, "%s/one.txt", dir);
  snprintf(src2, sizeof src2, "%s/two.txt", dir);
  fs_write_file(src1, "hello", 5);
  fs_write_file(src2, "world!", 6);
  snprintf(arc, sizeof arc, "%s/t.ppkg", dir);
  ZipInput in[2] = {{"pkg/one.txt", src1}, {"pkg/two.txt", src2}};
  char err[256];
  CHECK(zip_pack(in, 2, arc, err, sizeof err) == 0, "pack: %s", err);

  size_t len = 0;
  uint8_t *data = (uint8_t *)fs_read_file(arc, &len);
  CHECK(data != NULL, "read archive");
  if (data) {
    uint8_t *entry = NULL;
    size_t elen = 0;
    CHECK(zip_read_entry(data, len, "pkg/one.txt", &entry, &elen, err,
                         sizeof err) == 0 &&
              elen == 5 && memcmp(entry, "hello", 5) == 0,
          "read entry: %s", err);
    free(entry);
    CHECK(zip_has_entry(data, len, "pkg/two.txt"), "has entry");
    CHECK(!zip_has_entry(data, len, "pkg/nope"), "missing entry");
    entry = NULL;
    elen = 0;
    CHECK(zip_read_entry(data, len, "pkg/nope", &entry, &elen, err,
                         sizeof err) != 0,
          "missing entry accepted");
    CHECK(entry == NULL, "failed read produced a buffer");

    /* corrupt stored content -> CRC failure */
    uint8_t *copy = por_alloc(len);
    memcpy(copy, data, len);
    uint8_t *hit = NULL;
    for (size_t i = 0; i + 5 <= len; i++)
      if (memcmp(copy + i, "hello", 5) == 0) { hit = copy + i; break; }
    CHECK(hit != NULL, "content not found in archive");
    if (hit) {
      hit[0] = 'X';
      entry = NULL;
      elen = 0;
      int rc = zip_read_entry(copy, len, "pkg/one.txt", &entry, &elen, err,
                              sizeof err);
      CHECK(rc != 0, "corrupt content accepted");
      CHECK(strstr(err, "CRC") != NULL, "CRC message: %s", err);
      free(entry); /* NULL on failure: safe */
    }
    free(copy);

    /* extract + re-read files */
    char outdir[512];
    snprintf(outdir, sizeof outdir, "%s/out", dir);
    CHECK(zip_extract(data, len, outdir, err, sizeof err) == 0,
          "extract: %s", err);
    char f1[600];
    snprintf(f1, sizeof f1, "%s/pkg/one.txt", outdir);
    char *got = fs_read_file(f1, NULL);
    CHECK(got && strcmp(got, "hello") == 0, "extracted content");
    free(got);
    free(data);
  }
  fs_rm_rf(dir);
  free(dir);
}

/* ---- resolver (in-process version table) ------------------------------- */

typedef struct {
  const char *name;
  const char *version;
  const char *sha;
  const char *deps; /* "n:range n:range" or "" */
  const char *pooria;
} TVer;

static TVer k_vers[] = {
    {"alpha", "1.0.0", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "", ""},
    {"alpha", "1.1.0", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "", ""},
    {"alpha", "2.0.0", "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc", "", ""},
    {"beta", "1.0.0", "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd", "alpha ^1.0.0", ""},
    {"gamma", "1.0.0", "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", "alpha >=1.1.0 <2.0.0", ""},
    {"clash1", "1.0.0", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "victim <2.0.0", ""},
    {"clash2", "1.0.0", "1111111111111111111111111111111111111111111111111111111111111111", "victim >=2.0.0", ""},
    {"victim", "1.5.0", "2222222222222222222222222222222222222222222222222222222222222222", "", ""},
    {"victim", "2.5.0", "3333333333333333333333333333333333333333333333333333333333333333", "", ""},
    {"aa", "1.0.0", "9999999999999999999999999999999999999999999999999999999999999999", "victim <2.0.0", ""},
    {"zz", "1.0.0", "aaaa999999999999999999999999999999999999999999999999999999999999", "victim >=2.0.0", ""},
    {"loopa", "1.0.0", "4444444444444444444444444444444444444444444444444444444444444444", "loopb *", ""},
    {"loopb", "1.0.0", "5555555555555555555555555555555555555555555555555555555555555555", "loopa *", ""},
    {"oldie", "1.0.0", "6666666666666666666666666666666666666666666666666666666666666666", "", ""},
    {"newer", "1.0.0", "7777777777777777777777777777777777777777777777777777777777777777", "", ">=99.0.0"},
    {"newer", "1.1.0", "8888888888888888888888888888888888888888888888888888888888888888", "", ""},
};

static int test_gv(void *ud, const char *name, RegVersionList *out,
                   char *err, size_t errsz) {
  (void)ud;
  memset(out, 0, sizeof *out);
  int n = 0;
  for (size_t i = 0; i < sizeof k_vers / sizeof k_vers[0]; i++)
    if (strcmp(k_vers[i].name, name) == 0) n++;
  if (n == 0) {
    snprintf(err, errsz, "unknown test package '%s'", name);
    return -1;
  }
  out->items = por_calloc((size_t)n, sizeof(RegVersion));
  for (size_t i = 0; i < sizeof k_vers / sizeof k_vers[0]; i++) {
    if (strcmp(k_vers[i].name, name) != 0) continue;
    RegVersion *v = &out->items[out->n++];
    v->version = por_strdup(k_vers[i].version);
    v->sha256 = por_strdup(k_vers[i].sha);
    v->artifact_url = por_strdup("file:///dev/null");
    v->repository = por_strdup("https://github.com/t/t");
    v->pooria = por_strdup(k_vers[i].pooria);
    /* parse "n:range ..." */
    const char *p = k_vers[i].deps;
    while (*p) {
      char nbuf[128], rbuf[128];
      if (sscanf(p, "%127s %127s", nbuf, rbuf) != 2) break;
      v->dep_names = por_realloc(v->dep_names,
                                 sizeof(char *) * (size_t)(v->ndeps + 1));
      v->dep_ranges = por_realloc(v->dep_ranges,
                                  sizeof(char *) * (size_t)(v->ndeps + 1));
      v->dep_names[v->ndeps] = por_strdup(nbuf);
      v->dep_ranges[v->ndeps] = por_strdup(rbuf);
      v->ndeps++;
      p = strchr(p, ' ');
      if (!p) break;
      p++;
      p = strchr(p, ' ');
      if (!p) break;
      p++;
    }
  }
  return 0;
}

static int run_resolve(const char *const *names, const char *const *ranges,
                       int n, const Lockfile *pins, ResolveResult *out,
                       char *err, size_t errsz) {
  ResolveInput in;
  memset(&in, 0, sizeof in);
  in.get_versions = test_gv;
  in.ud = NULL;
  in.pins = pins;
  return resolve_run(names, ranges, n, &in, out, err, errsz);
}

static const ResolveEntry *find_ent(const ResolveResult *r,
                                    const char *name) {
  for (int i = 0; i < r->n; i++)
    if (strcmp(r->items[i].name, name) == 0) return &r->items[i];
  return NULL;
}

static void test_resolver(void) {
  char err[1024];
  ResolveResult res;

  /* exact + newest-within-range */
  const char *n1[] = {"alpha"};
  const char *r1[] = {"1.0.0"};
  CHECK(run_resolve(n1, r1, 1, NULL, &res, err, sizeof err) == 0,
        "exact resolve: %s", err);
  const ResolveEntry *e = find_ent(&res, "alpha");
  CHECK(e && strcmp(e->version, "1.0.0") == 0, "exact version");
  resolve_result_free(&res);

  const char *r2[] = {"^1.0.0"};
  CHECK(run_resolve(n1, r2, 1, NULL, &res, err, sizeof err) == 0,
        "caret resolve: %s", err);
  e = find_ent(&res, "alpha");
  CHECK(e && strcmp(e->version, "1.1.0") == 0, "caret picks newest: %s",
        e ? e->version : "-");
  resolve_result_free(&res);

  /* diamond: beta->alpha ^1.0.0, gamma->alpha >=1.1.0 <2.0.0 */
  const char *n3[] = {"beta", "gamma"};
  const char *r3[] = {"*", "*"};
  CHECK(run_resolve(n3, r3, 2, NULL, &res, err, sizeof err) == 0,
        "diamond: %s", err);
  int alpha_n = 0;
  for (int i = 0; i < res.n; i++)
    if (strcmp(res.items[i].name, "alpha") == 0) alpha_n++;
  CHECK(alpha_n == 1, "alpha resolved %d times", alpha_n);
  e = find_ent(&res, "alpha");
  CHECK(e && strcmp(e->version, "1.1.0") == 0, "diamond version: %s",
        e ? e->version : "-");
  resolve_result_free(&res);

  /* root conflict: two incompatible ranges for one package */
  const char *n4[] = {"alpha", "alpha"};
  const char *r4[] = {"^1.0.0", ">=2.0.0"};
  CHECK(run_resolve(n4, r4, 2, NULL, &res, err, sizeof err) != 0,
        "root conflict accepted");
  CHECK(strstr(err, "alpha") != NULL, "conflict names package: %s", err);
  resolve_result_free(&res);

  /* dependency conflict with required-by context */
  const char *n5[] = {"clash1", "clash2"};
  const char *r5[] = {"*", "*"};
  CHECK(run_resolve(n5, r5, 2, NULL, &res, err, sizeof err) != 0,
        "dep conflict accepted");
  CHECK(strstr(err, "victim") != NULL, "names victim: %s", err);
  CHECK(strstr(err, "clash") != NULL, "names requirer: %s", err);
  resolve_result_free(&res);

  /* requirer ordered AFTER its dependency in the tree (victim resolves
   * before zz): the clash must still fail the resolution */
  const char *nzz[] = {"aa", "zz"};
  const char *rzz[] = {"*", "*"};
  CHECK(run_resolve(nzz, rzz, 2, NULL, &res, err, sizeof err) != 0,
        "late requirer conflict accepted");
  CHECK(strstr(err, "victim") != NULL, "late conflict names victim: %s", err);
  CHECK(strstr(err, "zz") != NULL, "late conflict names requirer: %s", err);
  resolve_result_free(&res);

  /* cycle detection */
  const char *n6[] = {"loopa"};
  const char *r6[] = {"*"};
  CHECK(run_resolve(n6, r6, 1, NULL, &res, err, sizeof err) != 0,
        "cycle accepted");
  CHECK(strstr(err, "loop") != NULL || strstr(err, "cycle") != NULL,
        "cycle message: %s", err);
  resolve_result_free(&res);

  /* pins win over newer versions */
  Lockfile pins;
  lockfile_init(&pins);
  lockfile_set(&pins, "alpha", "1.0.0", "r", "a",
               "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
               NULL, NULL, 0);
  CHECK(run_resolve(n1, r2, 1, &pins, &res, err, sizeof err) == 0,
        "pinned resolve: %s", err);
  e = find_ent(&res, "alpha");
  CHECK(e && strcmp(e->version, "1.0.0") == 0, "pin respected: %s",
        e ? e->version : "-");
  resolve_result_free(&res);
  lockfile_free(&pins);

  /* compiler-compat range: 1.0.0 requires pooria >=99 -> skipped */
  const char *n7[] = {"newer"};
  const char *r7[] = {"*"};
  CHECK(run_resolve(n7, r7, 1, NULL, &res, err, sizeof err) == 0,
        "compat resolve: %s", err);
  e = find_ent(&res, "newer");
  CHECK(e && strcmp(e->version, "1.1.0") == 0,
        "incompatible version skipped: %s", e ? e->version : "-");
  resolve_result_free(&res);

  /* determinism: identical input, identical output */
  ResolveResult a, b;
  CHECK(run_resolve(n3, r3, 2, NULL, &a, err, sizeof err) == 0, "det a");
  CHECK(run_resolve(n3, r3, 2, NULL, &b, err, sizeof err) == 0, "det b");
  CHECK(a.n == b.n, "det count");
  int same = a.n == b.n;
  for (int i = 0; same && i < a.n; i++)
    if (strcmp(a.items[i].name, b.items[i].name) != 0 ||
        strcmp(a.items[i].version, b.items[i].version) != 0 ||
        strcmp(a.items[i].sha256, b.items[i].sha256) != 0)
      same = 0;
  CHECK(same, "deterministic resolution");
  resolve_result_free(&a);
  resolve_result_free(&b);
}

/* ---- registry over a local directory (file paths, no network) ---------- */

static void test_registry_local(void) {
  char *dir = mktmp("reg");
  char p[600];
  snprintf(p, sizeof p, "%s/index.json", dir);
  const char *idx =
      "{\"registryVersion\": 1, \"name\": \"local-test\","
      " \"updated\": \"2026-01-01T00:00:00Z\","
      " \"packages\": [{\"name\": \"hello\", \"description\": \"greetings\","
      " \"latest\": \"1.0.0\", \"versions\": [\"1.0.0\"]}]}";
  fs_write_file(p, idx, strlen(idx));
  snprintf(p, sizeof p, "%s/packages/hello", dir);
  fs_mkdir_p(p);
  snprintf(p, sizeof p, "%s/packages/hello/package.json", dir);
  const char *meta =
      "{\"name\": \"hello\", \"description\": \"greetings\","
      " \"latest\": \"1.0.0\", \"versions\": [\"1.0.0\"]}";
  fs_write_file(p, meta, strlen(meta));

  /* artifact: a real file with a known sha */
  char art[600], arturl[800];
  snprintf(art, sizeof art, "%s/hello-1.0.0.ppkg", dir);
  fs_write_file(art, "PKGDATA", 7);
  char artsha[65];
  CHECK(sha256_file(art, artsha) == 0, "artifact hash");
  snprintf(arturl, sizeof arturl, "file://%s", art);
  snprintf(p, sizeof p, "%s/packages/hello/versions.json", dir);
  char vdoc[2048];
  snprintf(vdoc, sizeof vdoc,
           "{\"name\": \"hello\", \"versions\": [{"
           "\"version\": \"1.0.0\", \"sha256\": \"%s\","
           "\"url\": \"%s\","
           "\"repository\": \"https://github.com/o/hello\"}]}",
           artsha, arturl);
  fs_write_file(p, vdoc, strlen(vdoc));

  Registry r;
  char err[512];
  CHECK(reg_init(&r, dir, err, sizeof err) == 0, "reg_init: %s", err);
  Json *j = reg_index(&r, err, sizeof err);
  CHECK(j != NULL, "index fetch: %s", err);
  if (j) json_free(j);
  Json *meta_j = reg_package_meta(&r, "hello", err, sizeof err);
  CHECK(meta_j != NULL, "meta fetch: %s", err);
  if (meta_j) json_free(meta_j);
  Json *vj = reg_versions(&r, "hello", err, sizeof err);
  CHECK(vj != NULL, "versions fetch: %s", err);
  if (vj) {
    RegVersionList vl;
    CHECK(reg_versions_parse(vj, "hello", &vl, err, sizeof err) == 0,
          "versions parse: %s", err);
    CHECK(vl.n == 1 && strcmp(vl.items[0].version, "1.0.0") == 0,
          "version entry");
    reg_versions_free(&vl);
    json_free(vj);
  }

  /* download + verify */
  char dest[600];
  snprintf(dest, sizeof dest, "%s/fetched.bin", dir);
  CHECK(reg_download(&r, arturl, artsha, dest, err, sizeof err) == 0,
        "download: %s", err);
  char *got = fs_read_file(dest, NULL);
  CHECK(got && strcmp(got, "PKGDATA") == 0, "downloaded bytes");
  free(got);

  /* wrong checksum must be rejected */
  char wrongsha[65];
  memset(wrongsha, '0', 64);
  wrongsha[64] = '\0';
  snprintf(dest, sizeof dest, "%s/fetched2.bin", dir);
  CHECK(reg_download(&r, arturl, wrongsha, dest, err, sizeof err) != 0,
        "wrong sha accepted");
  CHECK(!fs_exists(dest), "partial file left behind");
  /* missing checksum must be rejected */
  CHECK(reg_download(&r, arturl, NULL, dest, err, sizeof err) != 0,
        "missing sha accepted");

  RegHit *hits = NULL;
  int nh = 0;
  CHECK(reg_search(&r, "greet", &hits, &nh, err, sizeof err) == 0 &&
            nh == 1,
        "search: %s (n=%d)", err, nh);
  reg_hits_free(hits, nh);

  reg_free(&r);
  fs_rm_rf(dir);
  free(dir);
}

/* ---- project/module bridge -------------------------------------------- */

static void write_file_at(const char *dir, const char *rel,
                          const char *content) {
  char path[700];
  snprintf(path, sizeof path, "%s/%s", dir, rel);
  char parent[700];
  snprintf(parent, sizeof parent, "%s", path);
  char *slash = strrchr(parent, '/');
  if (slash) {
    *slash = '\0';
    fs_mkdir_p(parent);
  }
  fs_write_file(path, content, strlen(content));
}

static void test_module_bridge(void) {
  char *root = mktmp("proj");
  write_file_at(root, "pooria.json",
                "{\"name\": \"app\", \"version\": \"0.1.0\"}");
  write_file_at(root, "pooria.lock",
                "{\"lockfileVersion\": 1, \"registry\": \"\","
                " \"packages\": [{\"name\": \"greeter\","
                " \"version\": \"1.2.0\","
                " \"resolved\": \"https://github.com/o/greeter\","
                " \"artifact\": \"file:///tmp/g.ppkg\","
                " \"sha256\": \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
                " \"dependencies\": {}}]}");
  write_file_at(root, ".pooria/packages/greeter/1.2.0/pooria.json",
                "{\"name\": \"greeter\", \"version\": \"1.2.0\","
                " \"main\": \"src/main.pooria\"}");
  write_file_at(root, ".pooria/packages/greeter/1.2.0/src/main.pooria",
                "function greet() as Text\n  return \"hi\".\nend\n");

  char *found = pkg_project_root(root);
  CHECK(found && strcmp(found, root) == 0, "project root: %s",
        found ? found : "NULL");
  free(found);

  char *key = NULL, *sname = NULL;
  char *src = pkg_module_source("greeter", root, &key, &sname);
  CHECK(src != NULL, "module source not found");
  if (src) {
    CHECK(strstr(src, "function greet") != NULL, "source content");
    CHECK(key && strcmp(key, "pkg:greeter@1.2.0") == 0, "key: %s",
          key ? key : "-");
    CHECK(sname && strstr(sname, "src/main.pooria") != NULL, "src name: %s",
          sname ? sname : "-");
  }
  free(src);
  free(key);
  free(sname);

  /* unknown package: NULL */
  key = sname = NULL;
  src = pkg_module_source("nope", root, &key, &sname);
  CHECK(src == NULL, "ghost package resolved");
  free(src);
  free(key);
  free(sname);

  fs_rm_rf(root);
  free(root);
}

int main(void) {
  test_sha256();
  test_json();
  test_semver();
  test_manifest();
  test_lockfile();
  test_zip();
  test_resolver();
  test_registry_local();
  test_module_bridge();
  printf("pkg: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
