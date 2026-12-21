/* Compile-time debug information collector (see dbg_info.h).
 *
 * Runs inside the compiler pipeline (CompileSession.dbg_collect) right
 * after codegen for each unit, so the slot numbers, captured flags and
 * types it records are exactly the ones the compiler assigned.
 *
 * All functions are addressed by index into DbgInfo.funcs because the
 * array reallocates while nested functions are collected.
 */

#include "dbg_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

DbgInfo *dbg_info_new(void) {
  DbgInfo *info = por_calloc(1, sizeof(DbgInfo));
  return info;
}

static char *xstrdup(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s);
  char *p = malloc(n + 1);
  if (!p) return NULL;
  memcpy(p, s, n + 1);
  return p;
}

void dbg_info_free(DbgInfo *info) {
  if (!info) return;
  for (int i = 0; i < info->n_funcs; i++) {
    DbgFunc *f = &info->funcs[i];
    free(f->name);
    free(f->file);
    if (f->param_names) {
      for (int j = 0; j < f->n_params; j++) free(f->param_names[j]);
      free(f->param_names);
    }
    for (int j = 0; j < f->n_locals; j++) {
      free(f->locals[j].name);
      free(f->locals[j].type);
    }
    free(f->locals);
  }
  free(info->funcs);
  free(info);
}

DbgFunc *dbg_info_find(DbgInfo *info, int proto_idx) {
  if (!info) return NULL;
  for (int i = 0; i < info->n_funcs; i++)
    if (info->funcs[i].proto_idx == proto_idx) return &info->funcs[i];
  return NULL;
}

DbgFunc *dbg_info_find_name(DbgInfo *info, const char *name) {
  if (!info || !name) return NULL;
  for (int i = 0; i < info->n_funcs; i++) {
    DbgFunc *f = &info->funcs[i];
    if (f->is_module) continue;
    if (f->name && strcmp(f->name, name) == 0) return f;
  }
  return NULL;
}

const char *dbg_info_file_for_proto(DbgInfo *info, int proto_idx) {
  DbgFunc *f = dbg_info_find(info, proto_idx);
  return f ? f->file : NULL;
}

/* ---- collection ------------------------------------------------------- */

typedef struct {
  DbgInfo *info;
  Arena *a;
  const char *file;
} Ctx;

static int func_add(DbgInfo *info, int proto_idx, const char *name,
                    const char *file, int decl_line, int end_line,
                    int is_module, int parent) {
  if (info->n_funcs == info->cap_funcs) {
    int nc = info->cap_funcs ? info->cap_funcs * 2 : 16;
    DbgFunc *nf = realloc(info->funcs, sizeof(DbgFunc) * (size_t)nc);
    if (!nf) return -1;
    info->funcs = nf;
    info->cap_funcs = nc;
  }
  int idx = info->n_funcs++;
  DbgFunc *f = &info->funcs[idx];
  memset(f, 0, sizeof *f);
  f->proto_idx = proto_idx;
  f->name = xstrdup(name ? name : "<anonymous>");
  f->file = xstrdup(file ? file : "<unknown>");
  f->decl_line = decl_line;
  f->end_line = end_line;
  f->is_module = is_module;
  f->parent = parent;
  f->inner = info;
  return idx;
}

/* Add a variable entry; strings are copied so they survive the per-round
 * AST arena being reset by the REPL. */
static DbgVar *var_add(DbgInfo *info, int fidx, const char *name,
                       const char *type, int slot, int is_global, int is_param,
                       int is_fix, int captured, int line, int scope_lo,
                       int scope_hi, int is_module, int param_index) {
  DbgFunc *f = &info->funcs[fidx];
  if (f->n_locals == f->cap_locals) {
    int nc = f->cap_locals ? f->cap_locals * 2 : 8;
    DbgVar *nv = realloc(f->locals, sizeof(DbgVar) * (size_t)nc);
    if (!nv) return NULL;
    f->locals = nv;
    f->cap_locals = nc;
  }
  DbgVar *v = &f->locals[f->n_locals++];
  memset(v, 0, sizeof *v);
  v->name = xstrdup(name ? name : "?");
  v->type = xstrdup(type ? type : "Any");
  v->slot = slot;
  v->is_global = is_global;
  v->is_param = is_param;
  v->is_fix = is_fix;
  v->captured = captured;
  v->line = line;
  v->scope_lo = scope_lo;
  v->scope_hi = scope_hi;
  v->is_module = is_module;
  v->param_index = param_index;
  return v;
}

static const char *display_type(Ctx *cx, Type *t) {
  if (!t) return "Any";
  char *s = type_to_string(cx->a, t);
  return s ? s : "Any";
}

static void collect_expr(Ctx *cx, Node *e, int fidx);
static void collect_block(Ctx *cx, Node *blk, int fidx, int hi);

static void collect_function(Ctx *cx, Node *fn, int parent_idx) {
  const char *name = fn->name;
  char anonbuf[64];
  if (!name) {
    snprintf(anonbuf, sizeof anonbuf, "<anonymous@%d>", fn->line);
    name = anonbuf;
  }
  int fidx = func_add(cx->info, fn->proto_idx, name, cx->file, fn->line,
                      fn->end_line ? fn->end_line : 0, 0, parent_idx);
  if (fidx < 0) return;
  FuncInfo *fi = fn->fi;
  {
    DbgFunc *f = &cx->info->funcs[fidx];
    f->n_params = fn->n_items;
    if (fn->n_items > 0) {
      f->param_names = calloc((size_t)fn->n_items, sizeof(char *));
      for (int i = 0; i < fn->n_items; i++) {
        Node *p = fn->items[i];
        f->param_names[i] = xstrdup(p->name ? p->name : "?");
        int cap = (fi && fi->param_captured) ? fi->param_captured[i] : 0;
        var_add(cx->info, fidx, p->name, display_type(cx, p->type), i, 0, 1, 0,
                cap, p->line, 0, 0, 0, i);
      }
    }
  }
  /* upvalues: one entry per capture; resolved names/types are filled in by
   * the post-pass from the lexical parent chain. */
  if (fi && fi->n_caps > 0) {
    for (int i = 0; i < fi->n_caps; i++) {
      Capture *c = &fi->caps[i];
      DbgVar *v = var_add(cx->info, fidx, c->name, "Any", i, 0, 0, 0, 1, 0,
                          0, 0, 0, -1);
      if (v) v->is_upval = 1;
    }
  }
  Node *body = fn->a;
  if (body) collect_block(cx, body, fidx, fn->end_line);
}

static void declare_var(Ctx *cx, Node *n, int fidx, int hi, int is_fix,
                        int slot_kind) {
  if (!n->name) return;
  int is_global = (slot_kind == 0 && n->res == RES_GLOBAL) ? 1 : 0;
  const char *ty;
  if (slot_kind == 2) ty = "Error";
  else if (n->kind == N_FUNCDECL || n->kind == N_FUNCEXPR) ty = "Func";
  else ty = display_type(cx, n->type);
  int lo = is_global && (n->kind == N_FUNCDECL || n->kind == N_NATIVEDECL) ? 1 : n->line;
  int shi = is_global ? 0 : hi;
  DbgVar *v = var_add(cx->info, fidx, n->name, ty, (int)n->slot, is_global, 0,
                      is_fix, n->captured, n->line, lo, shi, 0, -1);
  if (v) v->slot_kind = slot_kind;
}

static void collect_stmt(Ctx *cx, Node *s, int fidx, int hi) {
  if (!s) return;
  switch (s->kind) {
    case N_LET: case N_FIX:
      collect_expr(cx, s->a, fidx);
      declare_var(cx, s, fidx, hi, s->kind == N_FIX, 0);
      break;
    case N_FUNCDECL:
      declare_var(cx, s, fidx, hi, 0, 0);
      collect_function(cx, s, fidx);
      break;
    case N_NATIVEDECL:
      declare_var(cx, s, fidx, hi, 0, 0);
      break;
    case N_USE: {
      const char *nm = s->name ? s->name : (s->mod ? s->mod->name : NULL);
      if (nm) {
        DbgVar *v = var_add(cx->info, fidx, nm, "Module", (int)s->slot, 1, 0, 1,
                            0, s->line, 1, 0, 1, -1);
        if (v) v->slot_kind = 3;
      }
      break;
    }
    case N_TYPEDECL:
      break;
    case N_SET:
      collect_expr(cx, s->a, fidx);
      collect_expr(cx, s->b, fidx);
      break;
    case N_EXPRSTMT: case N_RETURN: case N_RAISE:
      collect_expr(cx, s->a, fidx);
      break;
    case N_IF: {
      collect_expr(cx, s->a, fidx);
      if (s->b) collect_block(cx, s->b, fidx, s->b->end_line ? s->b->end_line : hi);
      if (s->c) {
        if (s->c->kind == N_IF) collect_stmt(cx, s->c, fidx, hi);
        else if (s->c->kind == N_BLOCK)
          collect_block(cx, s->c, fidx, s->c->end_line ? s->c->end_line : hi);
      }
      break;
    }
    case N_WHILE:
      collect_expr(cx, s->a, fidx);
      if (s->b) collect_block(cx, s->b, fidx, s->b->end_line ? s->b->end_line : hi);
      break;
    case N_FORIN:
      collect_expr(cx, s->a, fidx);
      declare_var(cx, s, fidx, s->end_line ? s->end_line : hi, 0, 1);
      if (s->b) collect_block(cx, s->b, fidx, s->b->end_line ? s->b->end_line : hi);
      break;
    case N_FORRANGE:
      collect_expr(cx, s->a, fidx);
      collect_expr(cx, s->b, fidx);
      collect_expr(cx, s->c, fidx);
      declare_var(cx, s, fidx, s->end_line ? s->end_line : hi, 0, 1);
      if (s->d) collect_block(cx, s->d, fidx, s->d->end_line ? s->d->end_line : hi);
      break;
    case N_ATTEMPT:
      collect_block(cx, s->a, fidx, s->end_line ? s->end_line : hi);
      if (s->name) declare_var(cx, s, fidx, s->end_line ? s->end_line : hi, 0, 2);
      if (s->d) collect_block(cx, s->d, fidx, s->end_line ? s->end_line : hi);
      break;
    case N_BLOCK:
      collect_block(cx, s, fidx, s->end_line ? s->end_line : hi);
      break;
    case N_BREAK: case N_CONTINUE:
      break;
    default:
      collect_expr(cx, s, fidx);
      break;
  }
}

static void collect_block(Ctx *cx, Node *blk, int fidx, int hi) {
  if (!blk || blk->kind != N_BLOCK) return;
  int bhi = blk->end_line ? blk->end_line : hi;
  for (int i = 0; i < blk->n_items; i++) collect_stmt(cx, blk->items[i], fidx, bhi);
}

static void collect_expr(Ctx *cx, Node *e, int fidx) {
  if (!e) return;
  switch (e->kind) {
    case N_FUNCEXPR:
      collect_function(cx, e, fidx);
      return;
    case N_CALL:
      collect_expr(cx, e->a, fidx);
      for (int i = 0; i < e->n_items; i++) collect_expr(cx, e->items[i], fidx);
      return;
    case N_INDEX:
      collect_expr(cx, e->a, fidx);
      collect_expr(cx, e->b, fidx);
      return;
    case N_MEMBER:
      collect_expr(cx, e->a, fidx);
      return;
    case N_BINARY:
      collect_expr(cx, e->a, fidx);
      collect_expr(cx, e->b, fidx);
      return;
    case N_UNARY: case N_WIDEN:
      collect_expr(cx, e->a, fidx);
      return;
    case N_LISTLIT:
      for (int i = 0; i < e->n_items; i++) collect_expr(cx, e->items[i], fidx);
      return;
    case N_MAPLIT:
      for (int i = 0; i < e->n_items; i++) {
        collect_expr(cx, e->items[i], fidx);
        collect_expr(cx, e->items2[i], fidx);
      }
      return;
    case N_RECLIT:
      for (int i = 0; i < e->n_items; i++) collect_expr(cx, e->items[i], fidx);
      return;
    default:
      return;
  }
}

/* Resolve upvalue type displays from the enclosing function chain. */
static const char *lookup_type_in_chain(DbgInfo *info, int func_idx,
                                        const char *name) {
  int depth = 0;
  while (func_idx >= 0 && depth++ < 64) {
    DbgFunc *f = &info->funcs[func_idx];
    for (int i = f->n_locals - 1; i >= 0; i--) {
      DbgVar *v = &f->locals[i];
      if (v->is_upval || !v->name) continue;
      if (strcmp(v->name, name) == 0) return v->type;
    }
    func_idx = f->parent;
  }
  return NULL;
}

void dbg_info_collect(void *info_v, Arena *a, Node *program, ModuleInfo *mod,
                      Image *im, int init_proto, const char *file) {
  DbgInfo *info = (DbgInfo *)info_v;
  if (!info || !program) return;
  info->im = im;
  Ctx cx = { info, a, file ? file : (mod ? mod->name : "<unknown>") };

  int mf = func_add(info, program->proto_idx >= 0 ? program->proto_idx : init_proto,
                    mod ? mod->name : "<module>", cx.file, 1, 0, 1, -1);
  if (mf < 0) return;
  for (int i = 0; i < program->n_items; i++)
    collect_stmt(&cx, program->items[i], mf, 0);

  for (int i = 0; i < info->n_funcs; i++) {
    DbgFunc *f = &info->funcs[i];
    if (f->parent < 0) continue;
    for (int j = 0; j < f->n_locals; j++) {
      DbgVar *v = &f->locals[j];
      if (!v->is_upval || !v->name) continue;
      const char *ty = lookup_type_in_chain(info, f->parent, v->name);
      if (ty) {
        char *copy = xstrdup(ty);
        if (copy) {
          free(v->type);
          v->type = copy;
        }
      }
    }
  }
}
