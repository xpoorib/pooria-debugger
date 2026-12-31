#include "compile.h"
#include "pkgman.h"
#include "parser.h"
#include "codegen.h"
#include "stdlib_gen.h"

void cs_init(CompileSession *cs) {
  memset(cs, 0, sizeof *cs);
  arena_init(&cs->a);
  arena_init(&cs->a_round);
  diags_init(&cs->errs);
  image_init(&cs->img);
  vec_init(&cs->modules);
  vec_init(&cs->loading);
  vec_init(&cs->sources);
  cs->entry_module = -1;
  cs->next_global = POR_N_PRELUDE;
  cs->from_dir = por_strdup(".");
}

void cs_free(CompileSession *cs) {
  image_free(&cs->img);
  diags_free(&cs->errs);      /* stops using source-name pointers */
  vec_free(&cs->modules);
  vec_free(&cs->loading);
  arena_free(&cs->a);         /* AST nodes reference source names too */
  arena_free(&cs->a_round);
  for (int i = 0; i < cs->sources.len; i++)
    source_free((Source *)cs->sources.items[i]);
  vec_free(&cs->sources);
  free(cs->from_dir);
  memset(cs, 0, sizeof *cs);
}

/* Track a Source so its name/text outlive diagnostics and the AST. */
static Source *own_source(CompileSession *cs, Source *s) {
  vec_push(&cs->sources, s);
  return s;
}

void cs_clear_errors(CompileSession *cs) { diags_free(&cs->errs); }

void cs_end_round(CompileSession *cs) {
  diags_free(&cs->errs);      /* round diagnostics already printed */
  for (int i = 0; i < cs->sources.len; i++)
    source_free((Source *)cs->sources.items[i]);
  cs->sources.len = 0;
  arena_free(&cs->a_round);   /* dead AST nodes; never read again */
  arena_init(&cs->a_round);
}

/* ---- helpers ---------------------------------------------------------- */

static int key_in_vec(Vec *v, const char *key) {
  for (int i = 0; i < v->len; i++)
    if (strcmp((char *)v->items[i], key) == 0) return 1;
  return 0;
}

static ModuleInfo *find_module(CompileSession *cs, const char *key) {
  for (int i = 0; i < cs->modules.len; i++) {
    ModuleInfo *m = cs->modules.items[i];
    if (m->path && strcmp(m->path, key) == 0) return m; /* path holds the key */
  }
  return NULL;
}

static int img_add_const_str(Image *im, const char *s) {
  int len = (int)strlen(s);
  for (int i = 0; i < im->n_consts; i++)
    if (im->consts[i].kind == C_STR && im->consts[i].slen == len &&
        memcmp(im->consts[i].s, s, (size_t)len) == 0)
      return i;
  im->consts = por_realloc(im->consts, sizeof(Const) * (size_t)(im->n_consts + 1));
  Const *c = &im->consts[im->n_consts];
  c->kind = C_STR;
  c->s = por_strndup(s, (size_t)len);
  c->slen = len;
  c->i = c->n = 0;
  return im->n_consts++;
}

static void append_record(CompileSession *cs, RecordDef *rec) {
  Image *im = &cs->img;
  if (rec->global_idx >= 0) return; /* already appended */
  im->records = por_realloc(im->records, sizeof(RecordDef) * (size_t)(im->n_records + 1));
  RecordDef *d = &im->records[im->n_records];
  d->name = rec->name;
  d->nfields = rec->nfields;
  d->field_names = por_calloc((size_t)(rec->nfields ? rec->nfields : 1), sizeof(char *));
  d->field_len = por_calloc((size_t)(rec->nfields ? rec->nfields : 1), sizeof(int));
  d->field_types = NULL;
  for (int i = 0; i < rec->nfields; i++) {
    d->field_names[i] = rec->field_names[i];
    d->field_len[i] = rec->field_len[i];
  }
  d->global_idx = im->n_records;
  d->owner = rec->owner;
  rec->global_idx = im->n_records; /* NEW_RECORD operands read this */
  im->n_records++;
}

/* Register (or refresh) the ModuleDef for a compiled module. */
static int write_module_def(CompileSession *cs, ModuleInfo *mod, int init_proto) {
  Image *im = &cs->img;
  int user = mod->n_globals - POR_N_PRELUDE;
  if (user < 0) user = 0;

  /* collect user global names in slot order */
  char **names = por_calloc((size_t)(user ? user : 1), sizeof(char *));
  int k = 0;
  for (int i = 0; i < mod->n_syms && k < user; i++) {
    Sym *sy = &mod->syms[i];
    if (sy->kind == SYM_TYPE) continue;
    if (sy->slot < POR_N_PRELUDE) continue;
    if (sy->slot != POR_N_PRELUDE + k) {
      diags_add(&cs->errs, NULL, 0, 0, "internal: global slot ordering broken");
      free(names);
      return -1;
    }
    int kn = img_add_const_str(im, sy->name);
    names[k++] = im->consts[kn].s;
  }
  if (k != user) {
    diags_add(&cs->errs, NULL, 0, 0, "internal: global name count mismatch (%d vs %d)", k, user);
    free(names);
    return -1;
  }

  if (mod->module_idx >= 0) {
    /* refresh in place (REPL) */
    ModuleDef *m = &im->modules[mod->module_idx];
    free(m->global_names);
    m->global_names = names;
    m->n_globals = user;
    m->init_proto = init_proto;
    return 0;
  }

  im->modules = por_realloc(im->modules, sizeof(ModuleDef) * (size_t)(im->n_modules + 1));
  ModuleDef *m = &im->modules[im->n_modules];
  int kn = img_add_const_str(im, mod->name);
  m->name = im->consts[kn].s;
  m->init_proto = init_proto;
  m->n_globals = user;
  m->global_names = names;
  mod->module_idx = im->n_modules;
  return im->n_modules++;
}

/* ---- the use hook ----------------------------------------------------- */

static const char *stdlib_source(const char *name) {
  for (int i = 0; por_stdlib_sources[i].name; i++)
    if (strcmp(por_stdlib_sources[i].name, name) == 0)
      return por_stdlib_sources[i].src;
  return NULL;
}

static char *dir_of(const char *path) {
  const char *slash = strrchr(path, '/');
  if (!slash) return por_strdup(".");
  if (slash == path) return por_strdup("/");
  return por_strndup(path, (size_t)(slash - path));
}

static char *read_file_or_null(const char *path, char **out_name) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  Buf b;
  buf_init(&b);
  char tmp[8192];
  size_t n;
  while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_write(&b, tmp, n);
  int bad = ferror(f);
  fclose(f);
  if (bad) { buf_free(&b); return NULL; }
  *out_name = por_strdup(path);
  return buf_take(&b);
}

/* ---- F-9: installed-package import containment ------------------------
 * When the importing file lives inside .pooria/packages/<name>/<version>/,
 * quoted relative imports must resolve to files inside that same package
 * directory. Project files keep free relative traversal; only third-party
 * package code is confined. Lexical normalization is sufficient because the
 * installer never creates symlinks inside package directories. */

/* If dir is inside a package dir, write "<prefix>/.pooria/packages/<n>/<v>"
 * into out and return 1; otherwise return 0. */
static int package_root_of(const char *dir, char *out, size_t outsz) {
  const char *mark = ".pooria/packages/";
  const char *hit = strstr(dir, mark);
  if (!hit) return 0;
  const char *s = hit + strlen(mark);
  const char *slash1 = strchr(s, '/');
  if (!slash1) return 0;
  const char *ver = slash1 + 1;
  const char *slash2 = strchr(ver, '/');
  size_t n = slash2 ? (size_t)(slash2 - dir) : strlen(dir);
  if (n + 1 > outsz) return 0;
  memcpy(out, dir, n);
  out[n] = 0;
  return 1;
}

/* Lexically normalize a path: collapse "//", ".", and "x/.." pairs.
 * Returns malloc'd string; NULL if ".." climbs above the root. */
static char *path_normalize(const char *path) {
  enum { MAXSEGS = 256 };
  const char *segs[MAXSEGS];
  size_t lens[MAXSEGS];
  int n = 0;
  int absolute = path[0] == '/';
  const char *s = path;
  while (*s) {
    while (*s == '/') s++;
    if (!*s) break;
    const char *e = s;
    while (*e && *e != '/') e++;
    size_t len = (size_t)(e - s);
    if (len == 1 && s[0] == '.') {
      /* skip "." */
    } else if (len == 2 && s[0] == '.' && s[1] == '.') {
      if (n == 0) {
        if (absolute) return NULL; /* above root */
      } else {
        n--; /* pop */
      }
    } else {
      if (n >= MAXSEGS) return NULL;
      segs[n] = s;
      lens[n] = len;
      n++;
    }
    s = e;
  }
  size_t total = absolute ? 1 : 0;
  for (int i = 0; i < n; i++) total += lens[i] + (i ? 1 : 0);
  char *out = por_alloc(total + 1);
  size_t k = 0;
  if (absolute) out[k++] = '/';
  for (int i = 0; i < n; i++) {
    if (i) out[k++] = '/';
    memcpy(out + k, segs[i], lens[i]);
    k += lens[i];
  }
  out[k] = 0;
  return out;
}

/* 1 if child equals root or lives under it. */
static int path_within(const char *root, const char *child) {
  size_t rl = strlen(root);
  if (strncmp(root, child, rl) != 0) return 0;
  return child[rl] == 0 || child[rl] == '/' ||
         (rl > 0 && root[rl - 1] == '/');
}

/* forward */
static ModuleInfo *compile_unit(CompileSession *cs, Source *src, const char *key,
                                const char *display, const char *from_dir,
                                ModuleInfo *reuse);

static ModuleInfo *use_hook(void *ud, const char *name, const char *path,
                            const char *from_dir, int line, int col) {
  CompileSession *cs = ud;
  char *key = NULL;
  const char *src_text = NULL;
  char *file_text = NULL;
  char *src_name = NULL;
  char *resolved = NULL;

  if (path) {
    /* file import, relative to the importing file's directory */
    resolved = por_strdup(from_dir && *from_dir ? from_dir : ".");
    char *cand = por_alloc(strlen(resolved) + strlen(path) + 8);
    sprintf(cand, "%s/%s", resolved, path);
    /* F-9: inside an installed package, quoted imports may not escape it. */
    char pkgroot[768];
    if (package_root_of(resolved, pkgroot, sizeof pkgroot)) {
      char *norm = path_normalize(cand);
      char *rnorm = path_normalize(pkgroot);
      int escape = !norm || !rnorm || !path_within(rnorm, norm);
      free(norm);
      free(rnorm);
      if (escape) {
        const char *pn = strstr(pkgroot, ".pooria/packages/");
        pn = pn ? pn + strlen(".pooria/packages/") : "?";
        char pname[128];
        size_t nlen = 0;
        while (pn[nlen] && pn[nlen] != '/' && nlen + 1 < sizeof pname) {
          pname[nlen] = pn[nlen];
          nlen++;
        }
        pname[nlen] = 0;
        diags_add(&cs->errs, NULL, line, col,
                  "import \"%s\" escapes package '%s' "
                  "(package code may only import its own files)",
                  path, pname);
        free(resolved);
        free(cand);
        return NULL;
      }
    }
    file_text = read_file_or_null(cand, &src_name);
    /* Decide ".pooria" fallback on the BASENAME: `../lib/util` contains dots
     * from the parent segments but has no extension. */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!file_text && !strchr(base, '.')) {
      /* try adding .pooria */
      /* ".pooria" plus the NUL terminator is 8 bytes (was 5 for ".por"). */
      char *cand2 = por_alloc(strlen(cand) + 8);
      sprintf(cand2, "%s.pooria", cand);
      file_text = read_file_or_null(cand2, &src_name);
      if (file_text) { free(cand); cand = cand2; }
      else free(cand2);
    }
    if (!file_text) {
      diags_add(&cs->errs, NULL, line, col, "cannot load module \"%s\"", path);
      free(resolved);
      free(cand);
      return NULL;
    }
    key = cand;
    src_text = file_text;
    free(resolved);
  } else {
    /* bare name: standard library first, then installed packages */
    src_text = stdlib_source(name);
    if (src_text) {
      key = por_alloc(strlen(name) + 6);
      sprintf(key, "std:%s", name);
    } else {
      char *pkg_text = pkg_module_source(name, from_dir, &key, &src_name);
      if (pkg_text) {
        file_text = pkg_text; /* owned; freed with the other buffers */
        src_text = pkg_text;
      } else {
        diags_add(&cs->errs, NULL, line, col,
                  "unknown module '%s' (standard library modules are "
                  "Math, Strings, Collections, IO, Files, Time; "
                  "files must be quoted: use \"file\"; or install the "
                  "package with 'por install %s')", name, name);
        return NULL;
      }
    }
  }

  ModuleInfo *existing = find_module(cs, key);
  if (existing) { free(key); free(file_text); free(src_name); return existing; }
  if (key_in_vec(&cs->loading, key)) {
    diags_add(&cs->errs, NULL, line, col, "cyclic import of '%s'", path ? path : name);
    free(key); free(file_text); free(src_name);
    return NULL;
  }

  /* display name for path imports: basename without the .pooria suffix */
  char display_buf[128];
  const char *display = name;
  if (path) {
    const char *base = strrchr(src_name ? src_name : path, '/');
    base = base ? base + 1 : (src_name ? src_name : path);
    snprintf(display_buf, sizeof display_buf, "%s", base);
    char *dot = strrchr(display_buf, '.');
    if (dot && strcmp(dot, ".pooria") == 0) *dot = 0;
    display = display_buf;
  }

  Source *src = own_source(cs, source_from_string(src_name ? src_name : key, src_text));
  free(file_text);
  free(src_name);
  char *dir = dir_of(src->name);
  ModuleInfo *m = compile_unit(cs, src, key, display, dir, NULL);
  free(dir);
  free(key);
  return m;
}

/* ---- compiling one unit ----------------------------------------------- */

static ModuleInfo *compile_unit(CompileSession *cs, Source *src, const char *key,
                                const char *display, const char *from_dir,
                                ModuleInfo *reuse) {
  Image *im = &cs->img;
  vec_push(&cs->loading, (void *)key);

  Parser p;
  parser_init(&p, src, &cs->a_round, &cs->errs);
  Node *prog = parse_program(&p);
  if (!prog) {
    if (cs->loading.len > 0) cs->loading.len--;
    return NULL;
  }
  if (cs->repl_print && prog->n_items > 0) {
    Node *last = prog->items[prog->n_items - 1];
    if (last->kind == N_EXPRSTMT) last->flag = 1;
  }

  ModuleInfo *mod = reuse;
  if (!mod) {
    mod = arena_alloc(&cs->a, sizeof(ModuleInfo));
    mod->name = arena_strdup(&cs->a, display ? display : src->name);
    mod->module_idx = -1;
  }
  if (!mod->path) mod->path = arena_strdup(&cs->a, key ? key : "");

  SemaEnv env;
  memset(&env, 0, sizeof env);
  env.a = &cs->a;
  env.errs = &cs->errs;
  env.use_hook = use_hook;
  env.use_ud = cs;

  int next_global = reuse ? cs->next_global : POR_N_PRELUDE;
  int sym_snapshot = mod->n_syms;
  if (!sema_analyze(&env, prog, mod, from_dir, next_global)) {
    if (reuse) {
      /* roll back partial symbols so a corrected snippet reuses slots */
      mod->n_syms = sym_snapshot;
      cs->next_global = mod->n_globals;
    }
    if (cs->loading.len > 0) cs->loading.len--;
    return NULL;
  }
  if (reuse) cs->next_global = mod->n_globals;

  /* record table (dependency records were appended first) */
  for (int i = 0; i < prog->n_items; i++)
    if (prog->items[i]->kind == N_TYPEDECL && prog->items[i]->rec)
      append_record(cs, prog->items[i]->rec);

  int init_proto = im->n_protos; /* codegen adds the init proto first */
  if (codegen_module(&env, prog, mod, im) != 0) {
    if (cs->loading.len > 0) cs->loading.len--;
    return NULL;
  }
  if (write_module_def(cs, mod, init_proto) < 0) {
    if (cs->loading.len > 0) cs->loading.len--;
    return NULL;
  }
  if (cs->dbg_collect)
    cs->dbg_collect(cs->dbg_info, &cs->a, prog, mod, im, init_proto, src->name);

  if (!reuse) vec_push(&cs->modules, mod);
  if (cs->loading.len > 0) cs->loading.len--;
  return mod;
}

/* ---- public entry points ---------------------------------------------- */

static char *first_error(CompileSession *cs) {
  if (cs->errs.len == 0) return por_strdup("compilation failed");
  return por_strdup(cs->errs.items[0].msg);
}

static Image *finish(CompileSession *cs, ModuleInfo *mod, char **err) {
  Image *im = &cs->img;
  cs->entry_module = mod->module_idx;
  im->entry_module = mod->module_idx;
  im->entry_proto = im->modules[mod->module_idx].init_proto;
  cs->next_global = mod->n_globals;
  char *verr = NULL;
  if (image_verify(im, &verr) != 0) {
    diags_add(&cs->errs, NULL, 0, 0, "verification failed: %s", verr ? verr : "?");
    free(verr);
    *err = first_error(cs);
    return NULL;
  }
  if (cs->errs.len > 0) {
    *err = first_error(cs);
    return NULL;
  }
  *err = NULL;
  return im;
}

Image *cs_compile_file(CompileSession *cs, const char *path, char **err) {
  *err = NULL;
  char *text = NULL, *name = NULL;
  text = read_file_or_null(path, &name);
  if (!text) {
    *err = por_alloc(128);
    snprintf(*err, 128, "cannot read '%s'", path);
    return NULL;
  }
  Source *src = own_source(cs, source_from_string(name, text));
  free(text);
  free(name);
  char *dir = dir_of(path);
  char *key = por_strdup(path);
  ModuleInfo *mod = compile_unit(cs, src, key, NULL, dir, NULL);
  free(key);
  free(dir);
  if (!mod) {
    *err = first_error(cs);
    return NULL;
  }
  return finish(cs, mod, err);
}

Image *cs_compile_string(CompileSession *cs, const char *name,
                         const char *source, char **err) {
  *err = NULL;
  Source *src = own_source(cs, source_from_string(name, source));
  char *key = por_strdup(name);
  ModuleInfo *mod = compile_unit(cs, src, key, "main", cs->from_dir, NULL);
  free(key);
  if (!mod) {
    *err = first_error(cs);
    return NULL;
  }
  return finish(cs, mod, err);
}

Image *cs_compile_snippet(CompileSession *cs, const char *source, char **err) {
  *err = NULL;
  /* the persistent main module */
  ModuleInfo *main_mod = NULL;
  if (cs->entry_module >= 0)
    main_mod = cs->modules.items[0]; /* main is registered first */

  Source *src = own_source(cs, source_from_string("<repl>", source));
  char *key = por_strdup("<repl>");
  if (!main_mod) {
    main_mod = compile_unit(cs, src, key, "repl", cs->from_dir, NULL);
    free(key);
    if (!main_mod) { *err = first_error(cs); return NULL; }
    return finish(cs, main_mod, err);
  }
  /* subsequent snippets: reuse module info, symbols and global slots */
  main_mod = compile_unit(cs, src, key, "repl", cs->from_dir, main_mod);
  free(key);
  if (!main_mod) { *err = first_error(cs); return NULL; }
  return finish(cs, main_mod, err);
}
