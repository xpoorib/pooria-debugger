#define _POSIX_C_SOURCE 200809L /* opendir/readdir for lint/doc/clean */
/* The `por` command-line compiler and runner. */

#include "cmd_test.h"
#include "fmt.h"
#include "compile.h"
#include "cmd_pkg.h"
#include "fs.h"
#include "vm.h"
#include <errno.h>
#include <dirent.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

void repl_run(void); /* repl.c */

static void print_diags(CompileSession *cs) {
  diags_print(&cs->errs, stderr);
}

static int cmd_run(const char *path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  char *verr = NULL;
  VM *vm = vm_create(im, &verr);
  if (!vm) {
    fprintf(stderr, "pooria: %s\n", verr ? verr : "vm init failed");
    free(verr);
    cs_free(&cs);
    return 1;
  }
  free(verr);
  char *runerr = NULL;
  int rc = vm_run_program(vm, &runerr);
  int code = 0;
  if (rc != 0) {
    fprintf(stderr, "%s\n", runerr ? runerr : "runtime error");
    code = 1;
  } else if (vm->exit_requested) {
    code = vm->exit_code;
  }
  free(runerr);
  vm_destroy(vm);
  cs_free(&cs);
  return code;
}

static int cmd_build(const char *path, const char *out_path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  size_t len = 0;
  uint8_t *buf = pbc_serialize(im, &len);
  char *werr = NULL;
  if (fs_write_file_atomic(out_path, buf, len, &werr) != 0) {
    fprintf(stderr, "pooria: cannot write '%s': %s\n", out_path,
            werr ? werr : "write failed");
    free(werr);
    free(buf);
    cs_free(&cs);
    return 1;
  }
  free(buf);
  printf("wrote %s (%zu bytes)\n", out_path, len);
  cs_free(&cs);
  return 0;
}

static int cmd_check(const char *path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "check failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  printf("%s: OK (%d module(s), %d proto(s))\n", path, cs.img.n_modules, cs.img.n_protos);
  cs_free(&cs);
  return 0;
}


/* ---- por lint / por doc / por clean (audit O-2) ---------------------- */

/* Recursively collect files whose name ends with `suffix` (depth-capped,
 * symlinks never followed - same hardening as fmt/test walks). */
typedef int (*por_walk_fn)(const char *path, void *ud);

static int walk_collect(const char *dir, int depth, const char *suffix,
                        char ***out, int *n, int *cap) {
  if (depth > 64) return 0;
  DIR *d = opendir(dir);
  if (!d) return -1;
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    if (e->d_name[0] == '.') continue; /* hidden entries skipped */
    size_t dn = strlen(dir) + strlen(e->d_name) + 2;
    char *full = por_alloc(dn);
    snprintf(full, dn, "%s/%s", dir, e->d_name);
    if (fs_is_symlink(full)) { free(full); continue; }
    if (fs_is_dir(full)) {
      if (walk_collect(full, depth + 1, suffix, out, n, cap) != 0) {
        free(full);
        closedir(d);
        return -1;
      }
      free(full);
      continue;
    }
    size_t sl = strlen(e->d_name);
    size_t su = strlen(suffix);
    if (sl > su && strcmp(e->d_name + sl - su, suffix) == 0) {
      if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 32;
        *out = por_realloc(*out, (size_t)*cap * sizeof(char *));
      }
      (*out)[(*n)++] = full;
    } else {
      free(full);
    }
  }
  closedir(d);
  return 0;
}

static char **collect_files(const char *path, const char *suffix, int *n) {
  *n = 0;
  int cap = 0;
  char **list = NULL;
  if (fs_is_dir(path)) {
    if (walk_collect(path, 0, suffix, &list, n, &cap) != 0) {
      fprintf(stderr, "pooria: cannot read directory '%s'\n", path);
      for (int i = 0; i < *n; i++) free(list[i]);
      free(list);
      return NULL;
    }
    return list;
  }
  list = por_alloc(sizeof(char *));
  list[0] = por_strdup(path);
  *n = 1;
  return list;
}

/* por lint: compile diagnostics + whitespace hygiene + formatting drift.
 * Every finding is real and machine-checkable; exit 0 clean, 1 findings,
 * 2 usage/IO errors. */
static int lint_file(const char *path) {
  int findings = 0;
  size_t len = 0;
  char *src = fs_read_file(path, &len);
  if (!src) {
    fprintf(stderr, "pooria lint: cannot read '%s'\n", path);
    return -1;
  }
  /* line hygiene */
  size_t line = 1, start = 0;
  for (size_t i = 0; i <= len; i++) {
    if (i == len || src[i] == '\n') {
      size_t lend = i;
      if (lend > start && src[lend - 1] == '\r') {
        printf("%s:%zu: CRLF line ending (POSIX files use LF)\n", path, line);
        findings++;
        lend--;
      }
      size_t ws = lend;
      while (ws > start && (src[ws - 1] == ' ' || src[ws - 1] == '\t')) ws--;
      if (ws < lend) {
        printf("%s:%zu: trailing whitespace\n", path, line);
        findings++;
      }
      if (start < lend && src[start] == '\t') {
        printf("%s:%zu: tab indentation (POORIA uses spaces; run: por fmt)\n",
               path, line);
        findings++;
      }
      line++;
      start = i + 1;
    }
  }
  /* formatting drift (canonical formatter, same engine as por fmt) */
  DiagList diags;
  diags_init(&diags);
  char *fmt = por_fmt(src, len, path, &diags);
  if (!fmt) {
    /* syntax errors: report them as lint findings via the compiler */
    printf("%s: has syntax or formatting errors (see por check)\n", path);
    findings++;
  } else {
    if (strcmp(fmt, src) != 0) {
      printf("%s: not canonically formatted (run: por fmt)\n", path);
      findings++;
    }
    free(fmt);
  }
  diags_free(&diags);
  /* compile check (quiet; diagnostics carry path:line) */
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    diags_print(&cs.errs, stdout);
    if (cs.errs.len == 0)
      printf("%s: %s\n", path, err ? err : "compile failed");
    findings++;
  }
  free(err);
  cs_free(&cs);
  free(src);
  return findings;
}

static int cmd_lint(int argc, char **argv) {
  const char *paths[64];
  int npaths = 0;
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      printf("usage: por lint [path]...\n"
             "  Static checks over .pooria files: compiler diagnostics,\n"
             "  CRLF/trailing-whitespace/tab-indent hygiene, and\n"
             "  formatting drift. Default path is the current directory.\n"
             "  Exit codes: 0 clean, 1 findings, 2 usage/IO errors.\n");
      return 0;
    }
    if (argv[i][0] == '-' && argv[i][1]) {
      fprintf(stderr, "pooria lint: unknown option '%s'\n", argv[i]);
      return 2;
    }
    if (npaths < 64) paths[npaths++] = argv[i];
  }
  if (npaths == 0) paths[npaths++] = ".";
  int total_findings = 0, files = 0, io_err = 0;
  for (int i = 0; i < npaths; i++) {
    int n = 0;
    char **list = collect_files(paths[i], ".pooria", &n);
    if (!list) { io_err = 1; continue; }
    for (int k = 0; k < n; k++) {
      int f = lint_file(list[k]);
      if (f < 0) io_err = 1;
      else { total_findings += f; files++; }
      free(list[k]);
    }
    free(list);
  }
  if (io_err) return 2;
  printf("lint: %d file(s), %d finding(s)\n", files, total_findings);
  return total_findings ? 1 : 0;
}

/* por doc: signature-level Markdown from module comments and
 * function/native/type declarations (line-based; declarations are
 * single-line or brace-delimited, which the grammar guarantees). */
static int doc_file(const char *path, FILE *out) {
  size_t len = 0;
  char *src = fs_read_file(path, &len);
  if (!src) {
    fprintf(stderr, "pooria doc: cannot read '%s'\n", path);
    return -1;
  }
  fprintf(out, "## %s\n\n", path);

  /* split lines */
  char **lines = NULL;
  int nlines = 0, cap = 0;
  size_t ls = 0;
  for (size_t i = 0; i <= len; i++) {
    if (i == len || src[i] == '\n') {
      if (nlines == cap) {
        cap = cap ? cap * 2 : 64;
        lines = por_realloc(lines, (size_t)cap * sizeof(char *));
      }
      size_t l = i - ls;
      char *ln = por_alloc(l + 1);
      memcpy(ln, src + ls, l);
      if (l && ln[l - 1] == '\r') l--;
      ln[l] = 0; /* por_alloc is malloc - terminate explicitly */
      lines[nlines++] = ln;
      ls = i + 1;
    }
  }

  /* leading module comment block (before the first declaration/use) */
  int i = 0;
  while (i < nlines && (lines[i][0] == '#' || lines[i][0] == '\0')) i++;
  int floor = i; /* decl comments never reach above the module block */
  if (i > 0) {
    for (int k = 0; k < i; k++) {
      const char *t = lines[k];
      if (*t == '#') t++;
      if (*t == ' ') t++;
      fprintf(out, "%s\n", t);
    }
    fputc('\n', out);
  }

  /* imports */
  int any_use = 0;
  for (int k = 0; k < nlines; k++)
    if (strncmp(lines[k], "use ", 4) == 0) {
      if (!any_use) { fprintf(out, "Imports:\n\n"); any_use = 1; }
      fprintf(out, "- `%s`\n", lines[k]);
    }
  if (any_use) fputc('\n', out);

  /* declarations with their preceding comment block */
  for (; i < nlines; i++) {
    int is_decl = strncmp(lines[i], "function ", 9) == 0 ||
                  strncmp(lines[i], "native ", 7) == 0 ||
                  strncmp(lines[i], "type ", 5) == 0;
    if (!is_decl) continue;
    /* collect the comment block directly above (scan up, below floor) */
    int c = i - 1;
    while (c >= floor && lines[c][0] == '#') c--;
    int cend = i; /* comments occupy [c+1, cend) */
    /* name: skip the keyword prefix, then read the identifier */
    const char *start = lines[i];
    if (strncmp(start, "function ", 9) == 0) start += 9;
    else if (strncmp(start, "native ", 7) == 0) start += 7;
    else if (strncmp(start, "type ", 5) == 0) start += 5;
    const char *p = start;
    while (*p && *p != ' ' && *p != '(' && *p != '{') p++;
    char name[128];
    size_t nl = (size_t)(p - start);
    if (nl >= sizeof name) nl = sizeof name - 1;
    memcpy(name, start, nl);
    name[nl] = 0;
    fprintf(out, "### %s\n\n```pooria\n", name);
    /* signature: type decls span until closing brace */
    int k = i;
    fprintf(out, "%s\n", lines[k]);
    if (strncmp(lines[i], "type ", 5) == 0) {
      while (!(lines[k][0] == '}' ) && k + 1 < nlines) {
        k++;
        fprintf(out, "%s\n", lines[k]);
      }
      i = k;
    }
    fprintf(out, "```\n\n");
    for (int m = c + 1; m < cend; m++) {
      const char *t = lines[m] + 1;
      if (*t == ' ') t++;
      fprintf(out, "%s\n", t);
    }
    if (cend > c + 1) fputc('\n', out);
  }

  for (int k = 0; k < nlines; k++) free(lines[k]);
  free(lines);
  free(src);
  return 0;
}

static int cmd_doc(int argc, char **argv) {
  const char *out_path = NULL;
  const char *paths[64];
  int npaths = 0;
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      printf("usage: por doc [path]... [-o out.md]\n"
             "  Generate signature-level Markdown documentation from\n"
             "  module comments and function/native/type declarations.\n"
             "  Default: current directory, output to stdout.\n"
             "  Exit codes: 0 ok, 2 usage/IO errors.\n");
      return 0;
    }
    if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
      out_path = argv[++i];
      continue;
    }
    if (argv[i][0] == '-' && argv[i][1]) {
      fprintf(stderr, "pooria doc: unknown option '%s'\n", argv[i]);
      return 2;
    }
    if (npaths < 64) paths[npaths++] = argv[i];
  }
  if (npaths == 0) paths[npaths++] = ".";
  FILE *out = stdout;
  if (out_path) {
    out = fopen(out_path, "wb");
    if (!out) {
      fprintf(stderr, "pooria doc: cannot write '%s'\n", out_path);
      return 2;
    }
  }
  int rc = 0;
  for (int i = 0; i < npaths && rc == 0; i++) {
    int n = 0;
    char **list = collect_files(paths[i], ".pooria", &n);
    if (!list) { rc = 2; break; }
    for (int k = 0; k < n; k++) {
      if (doc_file(list[k], out) != 0) { rc = 2; break; }
      free(list[k]);
    }
    free(list);
  }
  if (out_path) fclose(out);
  return rc;
}

/* por clean: remove build artifacts (*.pbc) only - never sources,
 * manifests or lock files. */
static int clean_dir(const char *dir, int depth, int *removed) {
  if (depth > 64) return 0;
  DIR *d = opendir(dir);
  if (!d) {
    fprintf(stderr, "pooria clean: cannot read '%s'\n", dir);
    return -1;
  }
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    if (e->d_name[0] == '.') continue;
    size_t dn = strlen(dir) + strlen(e->d_name) + 2;
    char *full = por_alloc(dn);
    snprintf(full, dn, "%s/%s", dir, e->d_name);
    if (fs_is_symlink(full)) { free(full); continue; }
    if (fs_is_dir(full)) {
      int rc = clean_dir(full, depth + 1, removed);
      free(full);
      if (rc != 0) { closedir(d); return -1; }
      continue;
    }
    size_t sl = strlen(e->d_name);
    if (sl > 4 && strcmp(e->d_name + sl - 4, ".pbc") == 0) {
      if (fs_remove_file(full) == 0) {
        printf("removed %s\n", full);
        (*removed)++;
      } else {
        fprintf(stderr, "pooria clean: cannot remove '%s'\n", full);
        free(full);
        closedir(d);
        return -1;
      }
    }
    free(full);
  }
  closedir(d);
  return 0;
}

static int cmd_clean(int argc, char **argv) {
  const char *dir = ".";
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      printf("usage: por clean [directory]\n"
             "  Recursively removes build artifacts (*.pbc) under the\n"
             "  given directory (default: current). Sources, manifests\n"
             "  and lock files are never touched; symlinks are not\n"
             "  followed. Exit codes: 0 ok, 2 IO errors.\n");
      return 0;
    }
    if (argv[i][0] == '-' && argv[i][1]) {
      fprintf(stderr, "pooria clean: unknown option '%s'\n", argv[i]);
      return 2;
    }
    dir = argv[i];
  }
  int removed = 0;
  if (clean_dir(dir, 0, &removed) != 0) return 2;
  printf("clean: removed %d artifact(s)\n", removed);
  return 0;
}

static int cmd_dis(const char *path) {
  size_t n = strlen(path);
  if (n > 4 && strcmp(path + n - 4, ".pbc") == 0) {
    size_t sz = 0;
    char *rerr = NULL;
    uint8_t *buf =
        (uint8_t *)fs_read_file_max(path, POR_PBC_MAX_FILE, &sz, &rerr);
    if (!buf) {
      fprintf(stderr, "pooria: cannot read '%s': %s\n", path,
              rerr ? rerr : "read error");
      free(rerr);
      return 1;
    }
    char *err = NULL;
    Image *im = pbc_load(buf, sz, &err);
    free(buf);
    if (!im) {
      fprintf(stderr, "pooria: %s\n", err ? err : "load failed");
      free(err);
      return 1;
    }
    disasm_image(im, stdout);
    image_free(im);
    free(im);
    return 0;
  }
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  disasm_image(im, stdout);
  cs_free(&cs);
  return 0;
}

static int cmd_run_pbc(const char *path) {
  size_t sz = 0;
  char *rerr = NULL;
  uint8_t *buf =
      (uint8_t *)fs_read_file_max(path, POR_PBC_MAX_FILE, &sz, &rerr);
  if (!buf) {
    fprintf(stderr, "pooria: cannot read '%s': %s\n", path,
            rerr ? rerr : "read error");
    free(rerr);
    return 1;
  }
  char *err = NULL;
  Image *im = pbc_load(buf, sz, &err);
  free(buf);
  if (!im) {
    fprintf(stderr, "pooria: %s\n", err ? err : "load failed");
    free(err);
    return 1;
  }
  VM *vm = vm_create(im, &err);
  if (!vm) {
    fprintf(stderr, "pooria: %s\n", err ? err : "vm init failed");
    free(err);
    image_free(im);
    free(im);
    return 1;
  }
  free(err);
  char *runerr = NULL;
  int rc = vm_run_program(vm, &runerr);
  int code = 0;
  if (rc != 0) {
    fprintf(stderr, "%s\n", runerr ? runerr : "runtime error");
    code = 1;
  } else if (vm->exit_requested) {
    code = vm->exit_code;
  }
  free(runerr);
  vm_destroy(vm);
  image_free(im);
  free(im);
  return code;
}

static void usage(FILE *out) {
  fprintf(out,
    "pooria %s - the POORIA programming language\n"
    "\n"
    "usage:\n"
    "  por run <file.pooria>       compile and execute a program\n"
    "  por run <file.pbc>       execute compiled bytecode\n"
    "  por build <file.pooria> [-o out.pbc]\n"
    "                           compile to a .pbc bytecode file\n"
    "  por check <file.pooria>     parse, analyze and verify without running\n"
    "  por test [paths...]      run *_test.pooria programs (see --help)\n"
    "  por fmt [--check] <path> format source in place (comments kept)\n"
    "  por lint [path]...      static checks (compile, hygiene, fmt)\n"
    "  por doc [path]... [-o F] generate Markdown API docs\n"
    "  por clean [dir]         remove build artifacts (*.pbc)\n"
    "  por dis <file>           disassemble a .pooria or .pbc file\n"
    "  por repl                 start the interactive REPL\n"
    "  por <file.pooria>           shorthand for 'por run'\n"
    "  por version              print the version\n"
    "\n"
    "package manager:\n"
    "  por init [directory]     create a new project\n"
    "  por install [name[@ver]] add/sync dependencies\n"
    "  por remove <name>        drop a dependency\n"
    "  por update [name]        update within declared ranges\n"
    "  por list                 list installed packages\n"
    "  por search <query>       search the registry\n"
    "  por info <name>          registry details for a package\n"
    "  por verify               check installed package integrity\n"
    "  por publish [--upload]   pack a release (upload needs 'gh')\n"
    "  por validate [paths...]  validate manifests/lock/registry files\n",
    POR_VERSION);
}

int main(int argc, char **argv) {
#ifdef _WIN32
  /* Deterministic LF output for pipes and files (tests, tooling, logs).
   * A real console keeps the CRT text mode so interactive output gets
   * proper CRLF rendering. stdin stays in text mode so CRLF line endings
   * are normalized on input. */
  if (!_isatty(_fileno(stdout))) _setmode(_fileno(stdout), _O_BINARY);
  if (!_isatty(_fileno(stderr))) _setmode(_fileno(stderr), _O_BINARY);
#endif
  if (argc < 2) {
    repl_run();
    return 0;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0 ||
      strcmp(cmd, "-v") == 0) {
    printf("pooria %s\n", POR_VERSION);
    return 0;
  }
  if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
    usage(stdout);
    return 0;
  }
  if (strcmp(cmd, "repl") == 0) {
    repl_run();
    return 0;
  }
  if (strcmp(cmd, "run") == 0) {
    if (argc < 3) { fprintf(stderr, "por run: missing file\n"); return 2; }
    size_t n = strlen(argv[2]);
    if (n > 4 && strcmp(argv[2] + n - 4, ".pbc") == 0) return cmd_run_pbc(argv[2]);
    return cmd_run(argv[2]);
  }
  if (strcmp(cmd, "build") == 0) {
    if (argc < 3) { fprintf(stderr, "por build: missing file\n"); return 2; }
    const char *out = NULL;
    for (int i = 3; i < argc - 1; i++)
      if (strcmp(argv[i], "-o") == 0) out = argv[i + 1];
    char buf[4096];
    if (!out) {
      snprintf(buf, sizeof buf, "%s", argv[2]);
      char *dot = strrchr(buf, '.');
      if (dot && strcmp(dot, ".pooria") == 0) strcpy(dot, ".pbc");
      else strncat(buf, ".pbc", sizeof buf - strlen(buf) - 1);
      out = buf;
    }
    return cmd_build(argv[2], out);
  }
  if (strcmp(cmd, "check") == 0) {
    if (argc < 3) { fprintf(stderr, "por check: missing file\n"); return 2; }
    return cmd_check(argv[2]);
  }
  if (strcmp(cmd, "dis") == 0) {
    if (argc < 3) { fprintf(stderr, "por dis: missing file\n"); return 2; }
    return cmd_dis(argv[2]);
  }
  if (strcmp(cmd, "init") == 0) return cmd_init(argc - 2, argv + 2);
  if (strcmp(cmd, "install") == 0) return cmd_install(argc - 2, argv + 2);
  if (strcmp(cmd, "remove") == 0) return cmd_remove(argc - 2, argv + 2);
  if (strcmp(cmd, "update") == 0) return cmd_update(argc - 2, argv + 2);
  if (strcmp(cmd, "list") == 0) return cmd_list(argc - 2, argv + 2);
  if (strcmp(cmd, "search") == 0) return cmd_search(argc - 2, argv + 2);
  if (strcmp(cmd, "info") == 0) return cmd_info(argc - 2, argv + 2);
  if (strcmp(cmd, "verify") == 0) return cmd_verify(argc - 2, argv + 2);
  if (strcmp(cmd, "publish") == 0) return cmd_publish(argc - 2, argv + 2);
  if (strcmp(cmd, "validate") == 0) return cmd_validate(argc - 2, argv + 2);
  if (strcmp(cmd, "test") == 0) return cmd_test(argc - 2, argv + 2);
  if (strcmp(cmd, "fmt") == 0) {
    int check = 0;
    int nopts = 0;
    char **fargv = argv + 2; /* skip "<exe> fmt" */
    int fargc = argc - 2;
    for (int i = 0; i < fargc; i++) {
      if (strcmp(fargv[i], "--check") == 0) check = 1;
      else if (strcmp(fargv[i], "--help") == 0 || strcmp(fargv[i], "-h") == 0) {
        printf("usage: por fmt [--check] <file|dir>...\n"
               "  Formats POORIA source in place (or, with --check, only\n"
               "  lists files that are not canonically formatted).\n"
               "  Comments are preserved. Exit codes: 0 ok, 1 changes\n"
               "  needed (--check), 2 syntax or IO errors.\n");
        return 0;
      } else if (fargv[i][0] == '-' && fargv[i][1]) {
        fprintf(stderr, "pooria fmt: unknown option '%s'\n", fargv[i]);
        return 2;
      } else {
        fargv[nopts++] = fargv[i];
      }
    }
    if (nopts == 0) {
      fprintf(stderr, "usage: por fmt [--check] <file|dir>...\n");
      return 2;
    }
    return por_fmt_main(fargv, nopts, check);
  }
  if (strcmp(cmd, "pkg") == 0) {
    /* The package manager is real but its subcommands live at the top
     * level (por install, por publish, ...). Bare `por pkg` is help. */
    if (argc == 2 || (argc == 3 && (strcmp(argv[2], "--help") == 0 ||
                                    strcmp(argv[2], "-h") == 0))) {
      usage(stdout);
      return 0;
    }
    fprintf(stderr,
            "por pkg: package commands are top-level: por install, "
            "por remove, por update, por list, por search, por info, "
            "por verify, por publish, por validate (see 'por --help')\n");
    return 2;
  }
  if (strcmp(cmd, "lint") == 0) return cmd_lint(argc - 2, argv + 2);
  if (strcmp(cmd, "doc") == 0) return cmd_doc(argc - 2, argv + 2);
  if (strcmp(cmd, "clean") == 0) return cmd_clean(argc - 2, argv + 2);
  if (strcmp(cmd, "dbg") == 0 || strcmp(cmd, "lsp") == 0) {
    fprintf(stderr, "por %s: not available in this release (see ROADMAP.md)\n", cmd);
    return 2;
  }
  /* shorthand: por file.pooria */
  if (argc == 2) {
    size_t n = strlen(cmd);
    if (n > 4 && strcmp(cmd + n - 4, ".pbc") == 0) return cmd_run_pbc(cmd);
    return cmd_run(cmd);
  }
  fprintf(stderr, "por: unknown command '%s'\n", cmd);
  usage(stderr);
  return 2;
}
