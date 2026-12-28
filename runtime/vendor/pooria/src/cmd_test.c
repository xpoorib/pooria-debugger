#include "cmd_test.h"

#include "compile.h"
#include "fs.h"
#include "json.h"
#include "vm.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- discovery -------------------------------------------------------- */

static int has_suffix(const char *s, const char *suf) {
  size_t n = strlen(s), m = strlen(suf);
  return n >= m && strcmp(s + n - m, suf) == 0;
}

/* Recursively collect every "*_test.pooria" under dir into `out` (malloc'd
 * paths). Hidden entries (leading '.') are skipped: .git, .pooria, and
 * editor directories. Symbolic links are never followed (no traversal
 * outside the requested tree, no symlink cycles). Returns the number of
 * directories that could not be read. */
static int walk_dir(const char *dir, int depth, Vec *out) {
  if (depth > 64) {
    fprintf(stderr, "por test: directory depth limit reached at '%s'\n",
            dir);
    return 1;
  }
  DIR *d = opendir(dir);
  if (!d) {
    fprintf(stderr, "por test: cannot read directory '%s': %s\n", dir,
            strerror(errno));
    return 1;
  }
  int errs = 0;
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (e->d_name[0] == '.') continue;
    char *path = fs_join(dir, e->d_name);
    if (!path) continue;
    if (fs_is_symlink(path)) {
      free(path); /* never follow symlinks */
    } else if (fs_is_dir(path)) {
      errs += walk_dir(path, depth + 1, out);
      free(path);
    } else if (has_suffix(path, "_test.pooria")) {
      vec_push(out, path); /* owned */
    } else {
      free(path);
    }
  }
  closedir(d);
  return errs;
}

static int cmp_str(const void *a, const void *b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* ---- one test --------------------------------------------------------- */

typedef struct {
  char *file;
  int ok;
  char *stage;   /* "compile" | "run" | NULL */
  char *error;   /* diagnostics or runtime error (malloc'd) */
  char *output;  /* captured stdout (malloc'd) */
  long ms;
} TestResult;

static char *capture_diagnostics(CompileSession *cs) {
  if (cs->errs.len == 0) return NULL;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < cs->errs.len; i++) {
    Diag *d = &cs->errs.items[i];
    if (i) buf_putc(&b, '\n');
    buf_printf(&b, "%s:%d:%d: error: %s",
               d->file ? d->file : "?", d->line, d->col,
               d->msg ? d->msg : "compile error");
  }
  return buf_take(&b);
}

static char *slurp_stream(FILE *f) {
  if (!f) return NULL;
  fflush(f);
  rewind(f);
  Buf b;
  buf_init(&b);
  char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
    buf_write(&b, chunk, n);
  return buf_take(&b); /* never NULL: empty string if no output */
}

static long wall_ms_since(const struct timespec *t0) {
  struct timespec now;
  timespec_get(&now, TIME_UTC);
  long ms = (now.tv_sec - t0->tv_sec) * 1000 +
            (now.tv_nsec - t0->tv_nsec) / 1000000;
  return ms < 0 ? 0 : ms;
}

static TestResult run_one(const char *path) {
  TestResult r;
  memset(&r, 0, sizeof r);
  r.file = por_strdup(path);

  struct timespec t0;
  timespec_get(&t0, TIME_UTC);

  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    r.ok = 0;
    r.stage = por_strdup("compile");
    r.error = capture_diagnostics(&cs);
    if (!r.error && err) r.error = por_strdup(err);
    if (!r.error) r.error = por_strdup("compile failed");
    free(err);
    cs_free(&cs);
    r.ms = wall_ms_since(&t0);
    return r;
  }
  free(err);

  char *verr = NULL;
  VM *vm = vm_create(im, &verr);
  if (!vm) {
    r.ok = 0;
    r.stage = por_strdup("run");
    r.error = verr ? verr : por_strdup("vm init failed");
    free(verr);
    cs_free(&cs);
    r.ms = wall_ms_since(&t0);
    return r;
  }
  free(verr);

  /* Capture stdout; tests never read the real stdin (an empty stream
   * makes `input` fail loudly instead of hanging the suite). */
  FILE *outf = tmpfile();
  FILE *inf = tmpfile();
  vm->out = outf ? outf : stdout;
  if (inf) vm->in = inf;
  vm->no_trace = 1; /* the runner reports errors itself */

  char *runerr = NULL;
  int rc = vm_run_program(vm, &runerr);
  r.ms = wall_ms_since(&t0);

  r.output = slurp_stream(outf);
  if (rc != 0) {
    r.ok = 0;
    r.stage = por_strdup("run");
    r.error = runerr ? runerr : por_strdup("runtime error");
    runerr = NULL;
  } else if (vm->exit_requested && vm->exit_code != 0) {
    r.ok = 0;
    r.stage = por_strdup("run");
    Buf b;
    buf_init(&b);
    buf_printf(&b, "exited with code %d", vm->exit_code);
    r.error = buf_take(&b);
  } else {
    r.ok = 1;
  }
  free(runerr);

  vm->out = stdout;
  vm->in = stdin;
  if (outf) fclose(outf);
  if (inf) fclose(inf);
  vm_destroy(vm);
  cs_free(&cs);
  return r;
}

static void result_free(TestResult *r) {
  free(r->file);
  free(r->stage);
  free(r->error);
  free(r->output);
}

/* ---- output ----------------------------------------------------------- */

static void print_indented(const char *s, const char *pfx) {
  if (!s || !*s) return;
  const char *p = s;
  while (*p) {
    const char *nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p) : strlen(p);
    fprintf(stderr, "%s%.*s\n", pfx, (int)n, p);
    if (!nl) break;
    p = nl + 1;
  }
}

static void print_json(const TestResult *rs, int n, int passed, int failed) {
  Json *root = json_obj();
  Json *arr = json_arr();
  for (int i = 0; i < n; i++) {
    Json *t = json_obj();
    json_obj_set(t, "file", json_str(rs[i].file));
    json_obj_set(t, "status", json_str(rs[i].ok ? "pass" : "fail"));
    json_obj_set(t, "ms", json_num((double)rs[i].ms));
    if (rs[i].stage) json_obj_set(t, "stage", json_str(rs[i].stage));
    if (rs[i].error) json_obj_set(t, "error", json_str(rs[i].error));
    if (rs[i].output) json_obj_set(t, "output", json_str(rs[i].output));
    json_arr_push(arr, t);
  }
  json_obj_set(root, "tests", arr);
  json_obj_set(root, "passed", json_num((double)passed));
  json_obj_set(root, "failed", json_num((double)failed));
  char *text = json_dump(root, 1);
  printf("%s\n", text ? text : "{}");
  free(text);
  json_free(root);
}

/* ---- entry ------------------------------------------------------------ */

static void test_usage(FILE *out) {
  fprintf(out,
    "usage: por test [options] [paths...]\n"
    "\n"
    "Discovers and runs test programs. A test file is an ordinary .pooria\n"
    "program named '<something>_test.pooria'; it passes when it compiles and\n"
    "runs without an uncaught error. Use the prelude assert(cond, msg)\n"
    "for assertions. Directories are searched recursively (hidden\n"
    "directories are skipped); listed files run regardless of name.\n"
    "\n"
    "options:\n"
    "  -v, --verbose   show output of passing tests too\n"
    "      --json      machine-readable JSON report on stdout\n"
    "  -h, --help      show this help\n"
    "\n"
    "exit codes: 0 all passed, 1 failures, 2 usage/no tests found\n");
}

int cmd_test(int argc, char **argv) {
  int verbose = 0, want_json = 0;
  Vec paths;
  vec_init(&paths);

  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      test_usage(stdout);
      vec_free(&paths);
      return 0;
    } else if (strcmp(a, "-v") == 0 || strcmp(a, "--verbose") == 0) {
      verbose = 1;
    } else if (strcmp(a, "--json") == 0) {
      want_json = 1;
    } else if (a[0] == '-' && a[1] != '\0') {
      fprintf(stderr, "por test: unknown option '%s'\n", a);
      test_usage(stderr);
      vec_free(&paths);
      return 2;
    } else {
      vec_push(&paths, por_strdup(a));
    }
  }

  /* discover */
  Vec files;
  vec_init(&files);
  int walk_errs = 0;
  if (paths.len == 0) {
    walk_errs += walk_dir(".", 0, &files);
  } else {
    for (int i = 0; i < paths.len; i++) {
      const char *p = paths.items[i];
      if (fs_is_symlink(p) && fs_is_dir(p)) {
        fprintf(stderr,
                "por test: refusing to walk symlinked directory '%s'\n", p);
        walk_errs++;
      } else if (fs_is_dir(p)) {
        walk_errs += walk_dir(p, 0, &files);
      } else if (fs_exists(p)) {
        vec_push(&files, por_strdup(p));
      } else {
        fprintf(stderr, "por test: no such file or directory '%s'\n", p);
        for (int j = 0; j < files.len; j++) free(files.items[j]);
        vec_free(&files);
        for (int j = 0; j < paths.len; j++) free(paths.items[j]);
        vec_free(&paths);
        return 2;
      }
    }
  }
  for (int i = 0; i < paths.len; i++) free(paths.items[i]);
  vec_free(&paths);

  if (walk_errs > 0) {
    fprintf(stderr, "por test: %d director%s could not be read\n", walk_errs,
            walk_errs == 1 ? "y" : "ies");
    for (int j = 0; j < files.len; j++) free(files.items[j]);
    vec_free(&files);
    return 2;
  }
  if (files.len == 0) {
    fprintf(stderr, "por test: no '*_test.pooria' files found\n");
    vec_free(&files);
    return 2;
  }
  /* deterministic order; drop duplicate inputs */
  qsort(files.items, (size_t)files.len, sizeof(void *), cmp_str);
  int w = 0;
  for (int i = 0; i < files.len; i++) {
    if (w > 0 && strcmp((char *)files.items[w - 1],
                        (char *)files.items[i]) == 0) {
      free(files.items[i]);
      continue;
    }
    files.items[w++] = files.items[i];
  }
  files.len = w;
  const int nfiles = files.len;

  TestResult *results = por_calloc((size_t)nfiles, sizeof(TestResult));
  int passed = 0, failed = 0;
  struct timespec suite_t0;
  timespec_get(&suite_t0, TIME_UTC);

  for (int i = 0; i < nfiles; i++) {
    results[i] = run_one(files.items[i]);
    if (results[i].ok) passed++;
    else failed++;
    if (!want_json) {
      if (results[i].ok) {
        printf("PASS  %s (%ldms)\n", results[i].file, results[i].ms);
        if (verbose) print_indented(results[i].output, "      ");
      } else {
        printf("FAIL  %s (%ldms) [%s]\n", results[i].file, results[i].ms,
               results[i].stage ? results[i].stage : "error");
        if (results[i].output && *results[i].output) {
          fprintf(stderr, "      output:\n");
          print_indented(results[i].output, "    | ");
        }
        if (results[i].error) print_indented(results[i].error, "      ");
        fflush(stdout);
      }
    }
    free(files.items[i]);
  }
  vec_free(&files);

  long total_ms = wall_ms_since(&suite_t0);

  if (want_json) {
    print_json(results, nfiles, passed, failed);
  } else {
    printf("\n%d passed, %d failed  ·  %d file%s  ·  %ldms\n",
           passed, failed, nfiles, nfiles == 1 ? "" : "s", total_ms);
  }

  for (int i = 0; i < nfiles; i++) result_free(&results[i]);
  free(results);
  return failed == 0 ? 0 : 1;
}
