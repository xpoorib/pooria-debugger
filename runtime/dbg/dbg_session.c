#define _POSIX_C_SOURCE 200809L
/* POORIA debug session engine: VM hooks, breakpoints, stepping and
 * inspection. See dbg_session.h for the public API and docs/DEBUGGER.md
 * for the design. */

#include "dbg_internal.h"
#include "dbg_eval.h"
#include "dbg_info.h"
#include "stdlib_gen.h"
#include "portable.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

/* ================= small helpers ======================================= */

char *dbg_path_normalize(const char *path) {
  if (!path || !*path) return por_strdup("");
  if (strncmp(path, "std:", 4) == 0) return por_strdup(path);
  char *norm = fs_normalize(path);
  if (!norm) return por_strdup(path);
  if (norm[0] == '/' || (norm[0] && norm[1] == ':')) return norm;
  char *cwd = fs_cwd();
  if (!cwd) return norm;
  char *joined = fs_join(cwd, norm);
  free(cwd);
  free(norm);
  char *n2 = fs_normalize(joined);
  free(joined);
  return n2 ? n2 : por_strdup(path);
}

void dbg_varlist_init(DbgVarList *l) { memset(l, 0, sizeof *l); }

void dbg_varlist_free(DbgVarList *l) {
  for (int i = 0; i < l->n; i++) {
    free(l->items[i].name);
    free(l->items[i].value);
    free(l->items[i].type);
    free(l->items[i].eval_name);
  }
  free(l->items);
  memset(l, 0, sizeof *l);
}

static DbgVariable *vl_push(DbgVarList *l, const char *name, const char *value,
                            const char *type, int ref, const char *eval_name) {
  if (l->n == l->cap) {
    int nc = l->cap ? l->cap * 2 : 8;
    DbgVariable *ni = realloc(l->items, sizeof(DbgVariable) * (size_t)nc);
    if (!ni) return NULL;
    l->items = ni;
    l->cap = nc;
  }
  DbgVariable *v = &l->items[l->n++];
  memset(v, 0, sizeof *v);
  v->name = por_strdup(name ? name : "");
  v->value = por_strdup(value ? value : "");
  v->type = por_strdup(type ? type : "");
  v->variables_ref = ref;
  v->eval_name = eval_name ? por_strdup(eval_name) : NULL;
  v->named_count = -1;
  v->indexed_count = -1;
  return v;
}

void dbg_eval_result_free(DbgEvalResult *r) {
  free(r->value);
  free(r->type);
  free(r->error);
  memset(r, 0, sizeof *r);
}

void dbg_session_free_frames(DbgFrameInfo *f, int n) {
  for (int i = 0; i < n; i++) {
    free(f[i].name);
    free(f[i].file);
    free(f[i].source_name);
    free(f[i].instruction_ref);
  }
  free(f);
}

void dbg_bp_results_free(DbgBpResult *r, int n) {
  for (int i = 0; i < n; i++) free(r[i].message);
  free(r);
}

void dbg_session_free_bp_list(DbgBreakpoint *b, int n) {
  for (int i = 0; i < n; i++) {
    free(b[i].file);
    free(b[i].message);
    free(b[i].condition);
    free(b[i].hit_condition);
    free(b[i].log_message);
    free(b[i].func_name);
    free(b[i].inst_ref);
  }
  free(b);
}

void dbg_session_free_sources(char **paths, int n) {
  for (int i = 0; i < n; i++) free(paths[i]);
  free(paths);
}

void dbg_session_free_insns(DbgInsn *ins, int n) {
  for (int i = 0; i < n; i++) {
    free(ins[i].bytes);
    free(ins[i].text);
    free(ins[i].symbol);
    free(ins[i].file);
    free(ins[i].source_name);
  }
  free(ins);
}

static char *dupf(const char *s) { return s ? por_strdup(s) : NULL; }

/* ================= session struct ====================================== */

typedef struct {
  int id;
  int kind; /* 1 = scope of a frame, 2 = value */
  int vm_frame;
  Value value;
  int scope_kind;
  char *label;
} VarRef;

struct DbgSession {
  DbgFrontend fe;
  int has_fe;

  char *program_path;
  char *program_norm;
  char *program_dir;
  char *stdin_path;
  char *input_text;
  int use_stdin;
  FILE *prog_in;
  FILE *prog_in_opened;

  CompileSession cs;
  int cs_init_done;
  int compiled;
  DbgInfo *info;
  Image *im;
  int im_n_protos; /* verified program protos (evaluation protos are dropped) */
  int im_n_consts;
  VM *vm;
  DbgHooks hooks;
  int hooks_attached;
  Arena eval_arena;
  int eval_arena_init;

  int exit_code;
  int had_error;
  int finished;

  int paused;
  int pause_requested;
  int terminate_requested;
  int terminate_exit;
  int restart_requested;
  int resume_gen;
  int stop_on_entry;
  int in_evaluate;
  int poll_counter;

  DbgStepMode step_mode;
  int step_depth;
  int step_line;
  int step_mod;
  int step_ips[4];
  int step_nip;
  int step_pc;
  int step_from_call;

  DbgBreakpoint *bps;
  int n_bps, cap_bps;
  int next_bp_id;
  int exc_uncaught, exc_raised;

  DbgStopInfo stop;
  int have_stop;

  VarRef *refs;
  int n_refs, cap_refs;
  int next_ref;
};

/* ================= frame helpers ======================================= */

/* For the top frame inside a tick hook, f->ip is the instruction about to
 * run; report that one. For callers, ret_ip - 1 is the call site. */
static int frame_report_ip(VM *vm, int vm_frame, int in_tick) {
  Frame *f = &vm->frames[vm_frame];
  int ip = (vm_frame == vm->nframes - 1 && in_tick) ? f->ip : f->ret_ip;
  if (vm_frame == vm->nframes - 1 && !in_tick) ip = f->ip - 1;
  else if (vm_frame != vm->nframes - 1) ip = f->ret_ip - 1;
  if (ip < 0) ip = 0;
  return ip;
}

static void source_of_proto(DbgSession *s, const Proto *proto, char **out_file,
                            char **out_srcname) {
  int pidx = (int)(proto - s->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  *out_file = NULL;
  *out_srcname = NULL;
  const char *src = df && df->file ? df->file : (proto->name ? proto->name : NULL);
  if (!src) return;
  if (strncmp(src, "std:", 4) == 0 || src[0] == '<') {
    *out_srcname = por_strdup(src);
  } else {
    *out_file = dbg_path_normalize(src);
    *out_srcname = por_strdup(src);
  }
}

static void clear_stop_info(DbgSession *s) {
  free(s->stop.file);
  free(s->stop.source_name);
  free(s->stop.func_name);
  free(s->stop.exc_kind);
  free(s->stop.exc_message);
  memset(&s->stop, 0, sizeof s->stop);
  s->have_stop = 0;
}

static void fill_stop_location(DbgSession *s, DbgStopInfo *info, int vm_frame,
                               int in_tick) {
  VM *vm = s->vm;
  if (!vm || vm_frame < 0 || vm_frame >= vm->nframes) return;
  Frame *f = &vm->frames[vm_frame];
  info->frame_idx = vm_frame;
  info->line = dbg_proto_line(f->proto, frame_report_ip(vm, vm_frame, in_tick));
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  info->func_name = por_strdup(df && df->name ? df->name
                                              : (f->proto->name ? f->proto->name : "?"));
  source_of_proto(s, f->proto, &info->file, &info->source_name);
}

/* ================= variable references ================================= */

static int ref_add(DbgSession *s, int kind, int vm_frame, Value v,
                   int scope_kind, const char *label) {
  if (s->n_refs == s->cap_refs) {
    int nc = s->cap_refs ? s->cap_refs * 2 : 32;
    VarRef *nr = realloc(s->refs, sizeof(VarRef) * (size_t)nc);
    if (!nr) return 0;
    s->refs = nr;
    s->cap_refs = nc;
  }
  int id = ++s->next_ref;
  if (id < 1) id = s->next_ref = 1;
  VarRef *r = &s->refs[s->n_refs++];
  r->id = id;
  r->kind = kind;
  r->vm_frame = vm_frame;
  r->value = v;
  r->scope_kind = scope_kind;
  r->label = dupf(label);
  if (kind == 2 && s->vm) vm_dbg_root_push(s->vm, v);
  return id;
}

static VarRef *ref_find(DbgSession *s, int id) {
  for (int i = s->n_refs - 1; i >= 0; i--)
    if (s->refs[i].id == id) return &s->refs[i];
  return NULL;
}

static void refs_clear(DbgSession *s) {
  for (int i = 0; i < s->n_refs; i++) free(s->refs[i].label);
  s->n_refs = 0;
  if (s->vm) vm_dbg_roots_clear(s->vm);
}

/* ================= value description =================================== */

static char *format_text_value(Str *st) {
  Buf b;
  buf_init(&b);
  buf_putc(&b, '"');
  for (int i = 0; i < st->len; i++) {
    unsigned char c = (unsigned char)st->bytes[i];
    switch (c) {
      case '\n': buf_puts(&b, "\\n"); break;
      case '\t': buf_puts(&b, "\\t"); break;
      case '\r': buf_puts(&b, "\\r"); break;
      case '"': buf_puts(&b, "\\\""); break;
      case '\\': buf_puts(&b, "\\\\"); break;
      default:
        if (c < 0x20) buf_printf(&b, "\\x%02x", c);
        else buf_putc(&b, (char)c);
    }
  }
  buf_putc(&b, '"');
  return buf_take(&b);
}

char *dbg_value_display(VM *vm, Value v) {
  if (is_obj(v, OBJ_CELL)) v = ((Cell *)v.o)->v;
  if (is_obj(v, OBJ_STR)) return format_text_value((Str *)v.o);
  return vm ? vm_value_string(vm, v) : por_strdup("?");
}

typedef struct {
  char *value;
  char *type;
  int ref;
  int named;
  int indexed;
} Desc;

static Desc describe_value(DbgSession *s, int vm_frame, Value v,
                           const char *path) {
  Desc d;
  memset(&d, 0, sizeof d);
  VM *vm = s->vm;
  d.named = -1;
  d.indexed = -1;
  if (is_obj(v, OBJ_CELL)) v = ((Cell *)v.o)->v;
  d.type = por_strdup(vm ? vm_type_name(vm, v) : "?");
  int has_children = 0;
  int idx_count = -1;
  if (is_obj(v, OBJ_STR)) {
    d.value = format_text_value((Str *)v.o);
    return d;
  }
  if (is_obj(v, OBJ_LIST)) {
    idx_count = ((List *)v.o)->len;
    has_children = idx_count > 0;
    d.named = 0;
  } else if (is_obj(v, OBJ_MAP)) {
    d.named = ((Map *)v.o)->len;
    has_children = d.named > 0;
  } else if (is_obj(v, OBJ_REC)) {
    d.named = vm->im->records[((Rec *)v.o)->rec_idx].nfields;
    has_children = d.named > 0;
  } else if (is_obj(v, OBJ_MODULE)) {
    ModuleObj *mo = (ModuleObj *)v.o;
    d.named = vm->im->modules[mo->idx].n_globals;
    has_children = d.named > 0;
  } else if (is_obj(v, OBJ_ERROR)) {
    d.named = 2;
    has_children = 1;
  } else if (is_obj(v, OBJ_CLOSURE)) {
    Closure *c = (Closure *)v.o;
    Proto *p = &vm->im->protos[c->proto_idx];
    d.named = p->nparams + c->ncells;
    has_children = d.named > 0;
  }
  if (has_children && vm) d.ref = ref_add(s, 2, vm_frame, v, 0, path);
  if (idx_count >= 0) d.indexed = idx_count;
  if (!d.value) d.value = dbg_value_display(vm, v);
  return d;
}

/* ================= breakpoints ========================================= */

static void free_bp_fields(DbgBreakpoint *b) {
  free(b->file);
  free(b->message);
  free(b->condition);
  free(b->hit_condition);
  free(b->log_message);
  free(b->func_name);
  free(b->inst_ref);
  memset(b, 0, sizeof *b);
}

static DbgBreakpoint *bp_append(DbgSession *s, DbgBreakpoint bp) {
  if (s->n_bps == s->cap_bps) {
    int nc = s->cap_bps ? s->cap_bps * 2 : 16;
    DbgBreakpoint *nb = realloc(s->bps, sizeof(DbgBreakpoint) * (size_t)nc);
    if (!nb) return NULL;
    s->bps = nb;
    s->cap_bps = nc;
  }
  DbgBreakpoint *b = &s->bps[s->n_bps++];
  *b = bp;
  return b;
}

static void bp_remove_filter(DbgSession *s, int kind /*0 src, 1 func, 2 insn*/,
                             const char *file_norm) {
  int w = 0;
  for (int i = 0; i < s->n_bps; i++) {
    DbgBreakpoint *b = &s->bps[i];
    int match = 0;
    if (kind == 0 && !b->is_function && !b->is_instruction && file_norm && b->file &&
        strcmp(b->file, file_norm) == 0)
      match = 1;
    if (kind == 1 && b->is_function) match = 1;
    if (kind == 2 && b->is_instruction) match = 1;
    if (match) {
      free_bp_fields(b);
      continue;
    }
    if (w != i) s->bps[w] = s->bps[i];
    w++;
  }
  s->n_bps = w;
}

static int path_eq(DbgInfo *info, const char *a, const char *b) {
  (void)info;
  if (!a || !b) return 0;
  if (strcmp(a, b) == 0) return 1;
  if (strncmp(a, "std:", 4) == 0 || a[0] == '<') return 0;
  char *na = dbg_path_normalize(a);
  int eq = na && strcmp(na, b) == 0;
  free(na);
  return eq;
}

/* Resolve a source breakpoint against the compiled program. */
static void bp_resolve_source(DbgSession *s, DbgBreakpoint *b) {
  b->proto_idx = -1;
  b->actual_line = b->line;
  b->verified = 0;
  free(b->message);
  b->message = NULL;
  if (!s->im || !s->info || s->im_n_protos == 0) {
    b->message = por_strdup("program is not compiled yet");
    return;
  }
  int file_seen = 0;
  int exact = 0, near = 0;
  int near_proto = -1, near_line = 0, near_dist = 1 << 30;
  for (int i = 0; i < s->info->n_funcs; i++) {
    DbgFunc *df = &s->info->funcs[i];
    if (!path_eq(s->info, df->file, b->file)) continue;
    if (df->proto_idx < 0 || df->proto_idx >= s->im_n_protos) continue;
    const Proto *p = &s->im->protos[df->proto_idx];
    if (p->code_len <= 0) continue;
    file_seen = 1;
    for (int l = 0; l < p->nlines; l++) {
      int ln = (int)p->line_val[l];
      if (ln <= 0) continue;
      if (ln == b->line) {
        if (!exact || df->is_module) {
          /* module init proto wins for top-level lines; a function proto
           * that contains the line is used otherwise */
          exact = 1;
          b->proto_idx = df->proto_idx;
          b->actual_line = ln;
          if (df->is_module) break;
        }
        continue;
      }
      /* Only snap forward: a request on a blank/comment line binds to the
       * next executable line, but a line past the end of the function must
       * not bind backwards onto unrelated code. */
      if (ln < b->line) continue;
      int dist = ln - b->line;
      if (dist < near_dist) {
        near_dist = dist;
        near_proto = df->proto_idx;
        near_line = ln;
        near = 1;
      }
    }
    if (exact && b->proto_idx >= 0 && s->im->protos[b->proto_idx].name &&
        strcmp(s->im->protos[b->proto_idx].name, df->name ? df->name : "") == 0 &&
        df->is_module)
      break;
  }
  if (exact) {
    b->verified = 1;
    return;
  }
  if (!file_seen) {
    b->message = por_strdup("pending: source is not part of the compiled program");
    return;
  }
  if (near && near_line > 0) {
    b->verified = 1;
    b->proto_idx = near_proto;
    b->actual_line = near_line;
    return;
  }
  b->message = por_strdup("no executable code at this line");
}

static void bp_resolve_function(DbgSession *s, DbgBreakpoint *b) {
  b->proto_idx = -1;
  b->verified = 0;
  free(b->message);
  b->message = NULL;
  if (!s->im || !s->info || s->im_n_protos == 0) {
    b->message = por_strdup("program is not compiled yet");
    return;
  }
  const char *nm = b->func_name;
  if (!nm || !*nm) {
    b->message = por_strdup("empty function name");
    return;
  }
  const char *dot = strrchr(nm, '.');
  const char *base = dot ? dot + 1 : nm;
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < s->info->n_funcs; i++) {
      DbgFunc *df = &s->info->funcs[i];
      if (df->is_module || !df->name) continue;
      if (df->proto_idx < 0 || df->proto_idx >= s->im_n_protos) continue;
      int match;
      if (pass == 0) match = (strcmp(df->name, nm) == 0 || strcmp(df->name, base) == 0);
      else match = (strstr(df->name, base) != NULL);
      if (!match) continue;
      b->proto_idx = df->proto_idx;
      b->actual_line = df->decl_line;
      b->file = df->file ? (strncmp(df->file, "std:", 4) == 0 || df->file[0] == '<'
                               ? por_strdup(df->file)
                               : dbg_path_normalize(df->file))
                         : NULL;
      b->verified = 1;
      return;
    }
  }
  b->message = por_strdup("function name not found in the program");
}

static void bp_resolve_instruction(DbgSession *s, DbgBreakpoint *b) {
  b->proto_idx = -1;
  b->verified = 0;
  free(b->message);
  b->message = NULL;
  if (!s->im || s->im_n_protos == 0) {
    b->message = por_strdup("program is not compiled yet");
    return;
  }
  int proto = b->inst_proto;
  int off = b->inst_off;
  if (proto < 0 || proto >= s->im_n_protos) {
    b->message = por_strdup("invalid instruction reference");
    return;
  }
  Proto *p = &s->im->protos[proto];
  if (off < 0 || off >= p->code_len) {
    b->message = por_strdup("instruction offset out of range");
    return;
  }
  /* snap to the instruction containing off */
  int cur = 0;
  while (cur >= 0 && cur < p->code_len) {
    int n = dbg_insn_next(p, cur);
    if (n < 0) break;
    if (cur == off || (off > cur && off < n)) {
      off = cur;
      break;
    }
    cur = n;
  }
  b->inst_off = off;
  b->proto_idx = proto;
  b->actual_line = dbg_proto_line(p, off);
  b->verified = 1;
}

void dbg_session_resolve_breakpoints(DbgSession *s) {
  for (int i = 0; i < s->n_bps; i++) {
    DbgBreakpoint *b = &s->bps[i];
    if (b->is_function) bp_resolve_function(s, b);
    else if (b->is_instruction) bp_resolve_instruction(s, b);
    else bp_resolve_source(s, b);
    if (b->verified) b->cond_error_reported = 0;
  }
}

int dbg_session_set_source_breakpoints(DbgSession *s, const char *file,
                                       const DbgSrcBpRequest *reqs, int n,
                                       DbgBpResult **out) {
  *out = NULL;
  char *norm = dbg_path_normalize(file);
  bp_remove_filter(s, 0, norm);
  DbgBpResult *res = calloc((size_t)(n > 0 ? n : 1), sizeof(DbgBpResult));
  for (int i = 0; i < n; i++) {
    DbgBreakpoint b;
    memset(&b, 0, sizeof b);
    b.id = ++s->next_bp_id;
    b.file = por_strdup(norm);
    b.line = reqs[i].line;
    b.actual_line = reqs[i].line;
    b.condition = reqs[i].condition && *reqs[i].condition ? por_strdup(reqs[i].condition) : NULL;
    b.hit_condition = reqs[i].hit_condition && *reqs[i].hit_condition ? por_strdup(reqs[i].hit_condition) : NULL;
    b.log_message = reqs[i].log_message && *reqs[i].log_message ? por_strdup(reqs[i].log_message) : NULL;
    b.proto_idx = -1;
    DbgBreakpoint *stored = bp_append(s, b);
    if (stored) bp_resolve_source(s, stored);
    res[i].id = stored ? stored->id : 0;
    res[i].verified = stored ? stored->verified : 0;
    res[i].line = stored ? stored->actual_line : reqs[i].line;
    res[i].message = stored && !stored->verified && stored->message
                         ? por_strdup(stored->message) : NULL;
  }
  free(norm);
  *out = res;
  return n;
}

int dbg_session_set_function_breakpoints(DbgSession *s,
                                         const DbgFuncBpRequest *reqs, int n,
                                         DbgBpResult **out) {
  *out = NULL;
  bp_remove_filter(s, 1, NULL);
  DbgBpResult *res = calloc((size_t)(n > 0 ? n : 1), sizeof(DbgBpResult));
  for (int i = 0; i < n; i++) {
    DbgBreakpoint b;
    memset(&b, 0, sizeof b);
    b.id = ++s->next_bp_id;
    b.is_function = 1;
    b.func_name = por_strdup(reqs[i].name ? reqs[i].name : "");
    b.condition = reqs[i].condition && *reqs[i].condition ? por_strdup(reqs[i].condition) : NULL;
    b.hit_condition = reqs[i].hit_condition && *reqs[i].hit_condition ? por_strdup(reqs[i].hit_condition) : NULL;
    b.proto_idx = -1;
    DbgBreakpoint *stored = bp_append(s, b);
    if (stored) bp_resolve_function(s, stored);
    res[i].id = stored ? stored->id : 0;
    res[i].verified = stored ? stored->verified : 0;
    res[i].line = stored ? stored->actual_line : 0;
    res[i].message = stored && !stored->verified && stored->message
                         ? por_strdup(stored->message) : NULL;
  }
  *out = res;
  return n;
}

int dbg_session_set_instruction_breakpoints(DbgSession *s,
                                            const DbgInsnBpRequest *reqs,
                                            int n, DbgBpResult **out) {
  *out = NULL;
  bp_remove_filter(s, 2, NULL);
  DbgBpResult *res = calloc((size_t)(n > 0 ? n : 1), sizeof(DbgBpResult));
  for (int i = 0; i < n; i++) {
    DbgBreakpoint b;
    memset(&b, 0, sizeof b);
    b.id = ++s->next_bp_id;
    b.is_instruction = 1;
    b.inst_ref = por_strdup(reqs[i].instruction_ref ? reqs[i].instruction_ref : "");
    b.inst_proto = -1;
    b.inst_off = 0;
    b.condition = reqs[i].condition && *reqs[i].condition ? por_strdup(reqs[i].condition) : NULL;
    b.hit_condition = reqs[i].hit_condition && *reqs[i].hit_condition ? por_strdup(reqs[i].hit_condition) : NULL;
    const char *ref = b.inst_ref;
    const char *colon = ref ? strchr(ref, ':') : NULL;
    if (colon) {
      b.inst_proto = atoi(ref);
      b.inst_off = (int)(atoi(colon + 1) + (int)reqs[i].offset);
    } else if (ref && *ref) {
      b.inst_proto = atoi(ref);
      b.inst_off = (int)reqs[i].offset;
    }
    b.proto_idx = -1;
    DbgBreakpoint *stored = bp_append(s, b);
    if (stored) bp_resolve_instruction(s, stored);
    res[i].id = stored ? stored->id : 0;
    res[i].verified = stored ? stored->verified : 0;
    res[i].line = stored ? stored->actual_line : 0;
    res[i].message = stored && !stored->verified && stored->message
                         ? por_strdup(stored->message) : NULL;
  }
  *out = res;
  return n;
}

/* Executable lines for `file` come straight from the protos' line tables:
 * a line with a line-table entry in a proto compiled from that file is a
 * line a source breakpoint can bind to (bp_resolve_source uses the same
 * tables). Returns the first such line >= `line`, or none. */
int dbg_session_breakpoint_locations(DbgSession *s, const char *file, int line,
                                     int **out_lines) {
  *out_lines = NULL;
  if (!s->im || !s->info || !file || s->im_n_protos == 0) return 0;
  if (line < 1) line = 1;
  char *norm = dbg_path_normalize(file);
  int best = 0;
  for (int i = 0; i < s->info->n_funcs; i++) {
    DbgFunc *df = &s->info->funcs[i];
    if (df->proto_idx < 0 || df->proto_idx >= s->im_n_protos) continue;
    if (!path_eq(s->info, df->file, norm)) continue;
    const Proto *p = &s->im->protos[df->proto_idx];
    for (int l = 0; l < p->nlines; l++) {
      int ln = (int)p->line_val[l];
      if (ln < line) continue;
      if (best == 0 || ln < best) best = ln;
    }
  }
  free(norm);
  if (best == 0) return 0;
  int *arr = calloc(1, sizeof(int));
  if (!arr) return 0;
  arr[0] = best;
  *out_lines = arr;
  return 1;
}

void dbg_session_set_exception_filters(DbgSession *s, int stop_uncaught,
                                       int stop_raised) {
  s->exc_uncaught = stop_uncaught;
  s->exc_raised = stop_raised;
}
int dbg_session_exception_uncaught(const DbgSession *s) { return s->exc_uncaught; }
int dbg_session_exception_raised(const DbgSession *s) { return s->exc_raised; }

int dbg_session_breakpoints(DbgSession *s, DbgBreakpoint **out) {
  *out = NULL;
  if (s->n_bps == 0) return 0;
  DbgBreakpoint *arr = calloc((size_t)s->n_bps, sizeof(DbgBreakpoint));
  for (int i = 0; i < s->n_bps; i++) {
    DbgBreakpoint *src = &s->bps[i];
    DbgBreakpoint *dst = &arr[i];
    dst->id = src->id;
    dst->file = dupf(src->file);
    dst->line = src->line;
    dst->actual_line = src->actual_line;
    dst->verified = src->verified;
    dst->proto_idx = src->proto_idx;
    dst->message = dupf(src->message);
    dst->condition = dupf(src->condition);
    dst->hit_condition = dupf(src->hit_condition);
    dst->log_message = dupf(src->log_message);
    dst->hits = src->hits;
    dst->is_function = src->is_function;
    dst->func_name = dupf(src->func_name);
    dst->is_instruction = src->is_instruction;
    dst->inst_proto = src->inst_proto;
    dst->inst_off = src->inst_off;
    dst->inst_ref = dupf(src->inst_ref);
  }
  *out = arr;
  return s->n_bps;
}

int dbg_session_delete_breakpoint(DbgSession *s, int id) {
  for (int i = 0; i < s->n_bps; i++)
    if (s->bps[i].id == id) {
      free_bp_fields(&s->bps[i]);
      for (int j = i + 1; j < s->n_bps; j++) s->bps[j - 1] = s->bps[j];
      s->n_bps--;
      return 1;
    }
  return 0;
}

/* Set or clear the condition of the visible source breakpoint at
 * `file:line`, editing it in place so its id and state are preserved
 * (terminal debugger). Returns 1 when such a breakpoint exists. */
int dbg_session_condition_source_bp(DbgSession *s, const char *file, int line,
                                    const char *condition) {
  if (!file || !*file) return 0;
  char *norm = dbg_path_normalize(file);
  int ok = 0;
  for (int i = 0; i < s->n_bps; i++) {
    DbgBreakpoint *b = &s->bps[i];
    if (b->is_function || b->is_instruction || !b->file) continue;
    if (strcmp(b->file, norm) != 0) continue;
    if (b->line != line) continue;
    free(b->condition);
    b->condition = condition && *condition ? por_strdup(condition) : NULL;
    b->cond_error_reported = 0;
    ok = 1;
    break;
  }
  free(norm);
  return ok;
}

/* Replace the condition of breakpoint `id`. Returns 1 when the breakpoint
 * exists (and the condition was updated), 0 otherwise. */
int dbg_session_set_breakpoint_condition(DbgSession *s, int id,
                                         const char *condition) {
  for (int i = 0; i < s->n_bps; i++)
    if (s->bps[i].id == id) {
      free(s->bps[i].condition);
      s->bps[i].condition =
          condition && *condition ? por_strdup(condition) : NULL;
      s->bps[i].cond_error_reported = 0;
      return 1;
    }
  return 0;
}

const DbgBreakpoint *dbg_session_find_bp(const DbgSession *s, int id) {
  for (int i = 0; i < s->n_bps; i++)
    if (s->bps[i].id == id) return &s->bps[i];
  return NULL;
}

/* ================= frames / variables ================================== */

static int var_visible_at(const DbgVar *v, int line) {
  if (v->is_global || v->is_param || v->is_upval) return 1;
  if (line <= 0) return 1;
  if (v->line > 0 && v->line > line) return 0;
  if (v->scope_hi > 0 && line > v->scope_hi) return 0;
  if (v->scope_lo > 0 && line < v->scope_lo) return 0;
  return 1;
}

static DbgFrameInfo make_frame_info(DbgSession *s, int vm_frame, int in_tick) {
  VM *vm = s->vm;
  Frame *f = &vm->frames[vm_frame];
  DbgFrameInfo fi;
  memset(&fi, 0, sizeof fi);
  /* Frame ids are top-down: id 1 is the innermost (stopped) frame, as in
   * the Debug Adapter Protocol's stackFrames order. */
  fi.id = (vm->nframes - 1 - vm_frame) + 1;
  fi.vm_index = vm_frame;
  int ip = frame_report_ip(vm, vm_frame, in_tick);
  fi.line = dbg_proto_line(f->proto, ip);
  fi.column = 1;
  fi.module_idx = f->mod ? f->mod->idx : 0;
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  fi.name = por_strdup(df && df->name ? df->name
                                      : (f->proto->name ? f->proto->name : "?"));
  fi.is_module_init = (vm->im->modules && fi.module_idx >= 0 &&
                       fi.module_idx < vm->im->n_modules &&
                       vm->im->modules[fi.module_idx].init_proto == pidx);
  source_of_proto(s, f->proto, &fi.file, &fi.source_name);
  char refbuf[64];
  snprintf(refbuf, sizeof refbuf, "%d:%d", pidx, ip);
  fi.instruction_ref = por_strdup(refbuf);
  return fi;
}

int dbg_session_stack(DbgSession *s, DbgFrameInfo **out) {
  *out = NULL;
  VM *vm = s->vm;
  if (!vm || !s->paused) return 0;
  int n = vm->nframes - vm->start_depth;
  if (n <= 0) return 0;
  DbgFrameInfo *arr = calloc((size_t)n, sizeof(DbgFrameInfo));
  for (int i = 0; i < n; i++) {
    int vm_frame = vm->nframes - 1 - i;
    arr[i] = make_frame_info(s, vm_frame, 1);
  }
  *out = arr;
  return n;
}

/* Read the runtime value of a DbgVar in frame vm_frame. */
static int read_dbgvar(DbgSession *s, int vm_frame, const DbgVar *v, Value *out) {
  VM *vm = s->vm;
  Frame *f = &vm->frames[vm_frame];
  if (v->is_upval) {
    if (!f->cl || v->slot < 0 || v->slot >= f->cl->ncells) return 0;
    Value cell = f->cl->cells[v->slot];
    if (!is_obj(cell, OBJ_CELL)) return 0;
    *out = ((Cell *)cell.o)->v;
    return 1;
  }
  if (v->is_global) {
    if (!f->mod || v->slot < 0 || v->slot >= f->mod->globals_cap) return 0;
    *out = f->mod->globals[v->slot];
    return 1;
  }
  if (v->slot < 0 || f->base + v->slot >= vm->top) return 0;
  Value val = vm->stack[f->base + v->slot];
  if (is_obj(val, OBJ_CELL)) val = ((Cell *)val.o)->v;
  *out = val;
  return 1;
}

static void add_var_item(DbgSession *s, int vm_frame, const char *name,
                         const char *type_text, Value val, const char *eval_name,
                         DbgVarList *out) {
  (void)type_text;
  Desc d = describe_value(s, vm_frame, val, eval_name);
  DbgVariable *item = vl_push(out, name, d.value, d.type, d.ref, eval_name);
  if (item) {
    item->named_count = d.named;
    item->indexed_count = d.indexed;
  }
  free(d.value);
  free(d.type);
}

static void collect_scope_vars(DbgSession *s, int vm_frame, int kind,
                               DbgVarList *out) {
  VM *vm = s->vm;
  Frame *f = &vm->frames[vm_frame];
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  int line = dbg_proto_line(f->proto, frame_report_ip(vm, vm_frame, 1));
  if (!df) {
    if (kind != DBG_SCOPE_LOCALS) return;
    for (int i = 0; i < f->proto->nparams; i++) {
      Value v = f->base + i < vm->top ? vm->stack[f->base + i] : val_nil();
      const char *nm = f->proto->param_names && f->proto->param_names[i]
                           ? f->proto->param_names[i] : "?";
      add_var_item(s, vm_frame, nm, NULL, v, nm, out);
    }
    return;
  }
  if (kind == DBG_SCOPE_LOCALS) {
    for (int i = 0; i < df->n_locals; i++) {
      DbgVar *v = &df->locals[i];
      if (v->is_global) continue;
      if (!var_visible_at(v, line)) continue;
      Value val;
      if (!read_dbgvar(s, vm_frame, v, &val)) val = val_nil();
      add_var_item(s, vm_frame, v->name, v->type, val, v->name, out);
    }
  } else if (kind == DBG_SCOPE_GLOBALS) {
    for (int i = 0; i < df->n_locals; i++) {
      DbgVar *v = &df->locals[i];
      if (!v->is_global) continue;
      Value val;
      if (!read_dbgvar(s, vm_frame, v, &val)) continue;
      add_var_item(s, vm_frame, v->name, v->type, val, v->name, out);
    }
  } else if (kind == DBG_SCOPE_MODULES) {
    if (!f->mod || !vm->im->modules) return;
    ModuleDef *md = &vm->im->modules[f->mod->idx];
    for (int g = 0; g < md->n_globals; g++) {
      int slot = POR_N_PRELUDE + g;
      if (slot >= f->mod->globals_cap) continue;
      Value val = f->mod->globals[slot];
      add_var_item(s, vm_frame, md->global_names[g], NULL, val,
                   md->global_names[g], out);
    }
  }
}

int dbg_session_scope_ref(DbgSession *s, int frame_id, int kind) {
  if (!s->vm || !s->paused) return 0;
  int vm_frame = s->vm->nframes - frame_id;
  if (frame_id < 1 || vm_frame < 0 || vm_frame >= s->vm->nframes) return 0;
  return ref_add(s, 1, vm_frame, val_nil(), kind, NULL);
}

/* Compose `parent` + `child` into an expression path ("xs[0]", "p.x",
 * "m[\"k\"]"); malloc'd. When `parent` is NULL the result is NULL. */
static char *path_join(const char *parent, const char *child) {
  if (!parent || !parent[0] || !child) return NULL;
  Buf b;
  buf_init(&b);
  buf_puts(&b, parent);
  buf_puts(&b, child);
  return buf_take(&b);
}

static void collect_value_children(DbgSession *s, int vm_frame, Value v,
                                   DbgVarList *out, const char *path) {
  VM *vm = s->vm;
  if (is_obj(v, OBJ_CELL)) v = ((Cell *)v.o)->v;
  if (is_obj(v, OBJ_LIST)) {
    List *l = (List *)v.o;
    int n = l->len;
    for (int i = 0; i < n; i++) {
      char nm[32], en[32];
      snprintf(nm, sizeof nm, "%d", i);
      snprintf(en, sizeof en, "[%d]", i);
      char *cpath = path_join(path, en);
      Desc d = describe_value(s, vm_frame, l->items[i], cpath);
      free(cpath);
      DbgVariable *item = vl_push(out, nm, d.value, d.type, d.ref, en);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      free(d.value);
      free(d.type);
    }
  } else if (is_obj(v, OBJ_MAP)) {
    Map *m = (Map *)v.o;
    for (int i = 0; i < m->cap; i++) {
      if (m->state[i] != 1) continue;
      Value k = m->keys[i], val = m->vals[i];
      char *kbuf;
      if (is_obj(k, OBJ_STR)) {
        Str *st = (Str *)k.o;
        kbuf = por_strndup(st->bytes, (size_t)st->len);
      } else {
        kbuf = vm_value_string(vm, k);
      }
      Buf eb;
      buf_init(&eb);
      buf_putc(&eb, '[');
      if (is_obj(k, OBJ_STR)) {
        buf_putc(&eb, '"');
        for (int j = 0; kbuf && kbuf[j]; j++) {
          if (kbuf[j] == '"' || kbuf[j] == '\\') buf_putc(&eb, '\\');
          buf_putc(&eb, kbuf[j]);
        }
        buf_putc(&eb, '"');
      } else {
        buf_puts(&eb, kbuf ? kbuf : "");
      }
      buf_putc(&eb, ']');
      char *cpath = path_join(path, eb.data ? eb.data : "");
      Desc d = describe_value(s, vm_frame, val, cpath);
      free(cpath);
      DbgVariable *item = vl_push(out, kbuf ? kbuf : "?", d.value, d.type, d.ref,
                                  eb.data ? eb.data : NULL);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      buf_free(&eb);
      free(kbuf);
      free(d.value);
      free(d.type);
    }
  } else if (is_obj(v, OBJ_REC)) {
    Rec *r = (Rec *)v.o;
    RecordDef *def = &vm->im->records[r->rec_idx];
    for (int i = 0; i < def->nfields; i++) {
      char fbuf[192];
      snprintf(fbuf, sizeof fbuf, ".%s", def->field_names[i]);
      char *cpath = path_join(path, fbuf);
      Desc d = describe_value(s, vm_frame, r->fields[i], cpath);
      free(cpath);
      DbgVariable *item = vl_push(out, def->field_names[i], d.value, d.type, d.ref,
                                  def->field_names[i]);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      free(d.value);
      free(d.type);
    }
  } else if (is_obj(v, OBJ_MODULE)) {
    ModuleObj *mo = (ModuleObj *)v.o;
    ModuleDef *md = &vm->im->modules[mo->idx];
    for (int i = 0; i < md->n_globals; i++) {
      int slot = POR_N_PRELUDE + i;
      Value val = slot < mo->globals_cap ? mo->globals[slot] : val_nil();
      char fbuf[192];
      snprintf(fbuf, sizeof fbuf, ".%s", md->global_names[i]);
      char *cpath = path_join(path, fbuf);
      Desc d = describe_value(s, vm_frame, val, cpath);
      free(cpath);
      DbgVariable *item = vl_push(out, md->global_names[i], d.value, d.type,
                                  d.ref, md->global_names[i]);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      free(d.value);
      free(d.type);
    }
  } else if (is_obj(v, OBJ_ERROR)) {
    ErrObj *e = (ErrObj *)v.o;
    Value vals[2] = { e->message, e->kind };
    const char *names[2] = { "message", "kind" };
    for (int i = 0; i < 2; i++) {
      char fbuf[64];
      snprintf(fbuf, sizeof fbuf, ".%s", names[i]);
      char *cpath = path_join(path, fbuf);
      Desc d = describe_value(s, vm_frame, vals[i], cpath);
      free(cpath);
      DbgVariable *item = vl_push(out, names[i], d.value, d.type, d.ref, names[i]);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      free(d.value);
      free(d.type);
    }
  } else if (is_obj(v, OBJ_CLOSURE)) {
    Closure *c = (Closure *)v.o;
    Proto *p = &vm->im->protos[c->proto_idx];
    for (int i = 0; i < p->nparams; i++) {
      char nm[96];
      snprintf(nm, sizeof nm, "param %s",
               p->param_names && p->param_names[i] ? p->param_names[i] : "?");
      vl_push(out, nm, "<not available: function is not running>", "Any", 0, NULL);
    }
    for (int i = 0; i < c->ncells; i++) {
      Value cell = c->cells[i];
      if (!is_obj(cell, OBJ_CELL)) continue;
      Value cv = ((Cell *)cell.o)->v;
      char nm[64];
      snprintf(nm, sizeof nm, "upvalue %d", i);
      Desc d = describe_value(s, vm_frame, cv, NULL);
      DbgVariable *item = vl_push(out, nm, d.value, d.type, d.ref, NULL);
      if (item) {
        item->named_count = d.named;
        item->indexed_count = d.indexed;
      }
      free(d.value);
      free(d.type);
    }
  }
}

int dbg_session_variables(DbgSession *s, int ref, DbgVarList *out) {
  dbg_varlist_init(out);
  if (!s->vm || !s->paused) return -1;
  VarRef *r = ref_find(s, ref);
  if (!r) return -1;
  if (r->vm_frame < 0 || r->vm_frame >= s->vm->nframes) return -1;
  if (r->kind == 1) {
    collect_scope_vars(s, r->vm_frame, r->scope_kind, out);
    return 0;
  }
  if (r->kind == 2) {
    collect_value_children(s, r->vm_frame, r->value, out, r->label);
    return 0;
  }
  return -1;
}

/* ================= evaluator glue (dbg_internal.h) ===================== */

ModuleInfo *dbg_session_module_info(DbgSession *s, int module_idx) {
  if (!s->cs_init_done) return NULL;
  for (int i = 0; i < s->cs.modules.len; i++) {
    ModuleInfo *m = s->cs.modules.items[i];
    if (m->module_idx == module_idx) return m;
  }
  return NULL;
}

Arena *dbg_session_eval_arena(DbgSession *s) {
  if (!s->eval_arena_init) {
    arena_init(&s->eval_arena);
    s->eval_arena_init = 1;
  }
  return &s->eval_arena;
}

CompileSession *dbg_session_cs(DbgSession *s) { return &s->cs; }
const char *dbg_session_program_dir(DbgSession *s) {
  return s->program_dir ? s->program_dir : ".";
}

void dbg_eval_free_var(EvalVar *v) {
  free(v->name);
  free(v->type);
  memset(v, 0, sizeof *v);
}
void dbg_eval_free_vars(EvalVar *vars, int n) {
  for (int i = 0; i < n; i++) dbg_eval_free_var(&vars[i]);
  free(vars);
}

/* Collect the non-global variables visible in frame vm_frame (params,
 * upvalues and line-filtered locals) for the evaluator. Module globals are
 * deliberately not listed: the evaluator's synthetic function lives in the
 * frame's module, so globals, functions and imported modules resolve there
 * through sema against the module's real symbol table. */
int dbg_eval_collect_vars(DbgSession *s, int vm_frame, EvalVar **out) {
  *out = NULL;
  VM *vm = s->vm;
  if (!vm || vm_frame < 0 || vm_frame >= vm->nframes) return -1;
  Frame *f = &vm->frames[vm_frame];
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  int line = dbg_proto_line(f->proto, frame_report_ip(vm, vm_frame, 1));
  EvalVar *arr = NULL;
  int n = 0, cap = 0;
  #define EV_PUSH() do { \
    if (n == cap) { cap = cap ? cap * 2 : 16; arr = realloc(arr, sizeof(EvalVar) * (size_t)cap); } \
    memset(&arr[n], 0, sizeof(EvalVar)); \
  } while (0)
  if (!df) {
    for (int i = 0; i < f->proto->nparams; i++) {
      EV_PUSH();
      EvalVar *e = &arr[n++];
      const char *nm = f->proto->param_names && f->proto->param_names[i]
                           ? f->proto->param_names[i] : "?";
      e->name = por_strdup(nm);
      e->type = NULL;
      e->value = f->base + i < vm->top ? vm->stack[f->base + i] : val_nil();
      e->local_slot = i;
    }
    *out = arr;
    return n;
  }
  for (int i = 0; i < df->n_locals; i++) {
    DbgVar *v = &df->locals[i];
    if (v->is_global) continue;
    if (v->is_upval) continue; /* upvalues are inlined below with their own flag */
    if (!var_visible_at(v, line)) continue;
    Value val;
    if (!read_dbgvar(s, vm_frame, v, &val)) val = val_nil();
    EV_PUSH();
    EvalVar *e = &arr[n++];
    e->name = por_strdup(v->name);
    e->type = v->type ? por_strdup(v->type) : NULL;
    e->value = val;
    e->is_fix = v->is_fix;
    e->captured = v->captured;
    e->local_slot = v->slot;
  }
  /* upvalues: a closure's captured cells, when the function has debug info */
  for (int i = 0; i < df->n_locals; i++) {
    DbgVar *v = &df->locals[i];
    if (!v->is_upval) continue;
    Value val;
    if (!read_dbgvar(s, vm_frame, v, &val)) continue;
    EV_PUSH();
    EvalVar *e = &arr[n++];
    e->name = por_strdup(v->name);
    e->type = v->type ? por_strdup(v->type) : NULL;
    e->value = val;
    e->is_upval = 1;
    e->is_fix = v->is_fix;
    e->local_slot = v->slot;
  }
  #undef EV_PUSH
  *out = arr;
  return n;
}

/* Find the visible variable `name` of frame vm_frame (locals/params and
 * upvalues first, then the module's globals). */
int dbg_eval_find_var(DbgSession *s, int vm_frame, const char *name,
                      EvalVar *out) {
  memset(out, 0, sizeof *out);
  if (!s->vm || !s->vm->frames || vm_frame < 0 || vm_frame >= s->vm->nframes)
    return 0;
  VM *vm = s->vm;
  Frame *f = &vm->frames[vm_frame];
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  int line = dbg_proto_line(f->proto, frame_report_ip(vm, vm_frame, 1));
  if (df) {
    for (int i = df->n_locals - 1; i >= 0; i--) {
      DbgVar *dv = &df->locals[i];
      if (!dv->name || strcmp(dv->name, name) != 0) continue;
      if (!dv->is_global && !var_visible_at(dv, line)) continue;
      Value val;
      if (!read_dbgvar(s, vm_frame, dv, &val)) val = val_nil();
      out->name = por_strdup(dv->name);
      out->type = dv->type ? por_strdup(dv->type) : NULL;
      out->value = val;
      out->is_global = dv->is_global;
      out->slot = dv->slot;
      out->is_fix = dv->is_fix;
      out->is_upval = dv->is_upval;
      out->captured = dv->captured;
      out->local_slot = dv->slot;
      return 1;
    }
  }
  if (f->mod && vm->im->modules) {
    ModuleDef *md = &vm->im->modules[f->mod->idx];
    for (int g = 0; g < md->n_globals; g++) {
      if (strcmp(md->global_names[g], name) != 0) continue;
      int slot = POR_N_PRELUDE + g;
      if (slot >= f->mod->globals_cap) return 0;
      out->name = por_strdup(name);
      out->type = NULL;
      out->value = f->mod->globals[slot];
      out->is_global = 1;
      out->slot = slot;
      return 1;
    }
  }
  return 0;
}

/* Write `v` into the live storage of the visible variable `name` in frame
 * vm_frame (local slot, captured cell, upvalue cell or module global). */
int dbg_eval_store_var(DbgSession *s, int vm_frame, const char *name, Value v) {
  VM *vm = s->vm;
  if (!vm || vm_frame < 0 || vm_frame >= vm->nframes) return -1;
  Frame *f = &vm->frames[vm_frame];
  int pidx = (int)(f->proto - vm->im->protos);
  DbgFunc *df = dbg_info_find(s->info, pidx);
  int line = dbg_proto_line(f->proto, frame_report_ip(vm, vm_frame, 1));
  if (df) {
    for (int i = df->n_locals - 1; i >= 0; i--) {
      DbgVar *dv = &df->locals[i];
      if (!dv->name || strcmp(dv->name, name) != 0) continue;
      if (dv->is_global) {
        if (!f->mod || dv->slot < 0 || dv->slot >= f->mod->globals_cap) return -1;
        f->mod->globals[dv->slot] = v;
        return 0;
      }
      if (!var_visible_at(dv, line)) continue;
      if (dv->is_upval) {
        if (!f->cl || dv->slot < 0 || dv->slot >= f->cl->ncells) return -1;
        Value cell = f->cl->cells[dv->slot];
        if (!is_obj(cell, OBJ_CELL)) return -1;
        ((Cell *)cell.o)->v = v;
        return 0;
      }
      if (dv->slot < 0 || f->base + dv->slot >= vm->top) return -1;
      if (dv->captured) {
        Value cell = vm->stack[f->base + dv->slot];
        if (!is_obj(cell, OBJ_CELL)) return -1;
        ((Cell *)cell.o)->v = v;
        return 0;
      }
      vm->stack[f->base + dv->slot] = v;
      return 0;
    }
  }
  if (f->mod && vm->im->modules) {
    ModuleDef *md = &vm->im->modules[f->mod->idx];
    for (int g = 0; g < md->n_globals; g++)
      if (strcmp(md->global_names[g], name) == 0) {
        int slot = POR_N_PRELUDE + g;
        if (slot >= f->mod->globals_cap) return -1;
        f->mod->globals[slot] = v;
        return 0;
      }
  }
  return -1;
}

static void dbg_session_root_mark(DbgSession *s, int *mark) {
  if (mark) *mark = s->vm ? s->vm->n_dbg_roots : 0;
}
static void dbg_session_root_restore(DbgSession *s, int mark) {
  if (s->vm && mark >= 0 && mark <= s->vm->n_dbg_roots) s->vm->n_dbg_roots = mark;
}

/* ================= evaluation API ====================================== */

int dbg_session_evaluate(DbgSession *s, int frame_id, const char *expr,
                         int allow_statements, DbgEvalResult *out) {
  memset(out, 0, sizeof *out);
  if (!s->vm || !s->paused) {
    out->ok = 0;
    out->error = por_strdup("the program is not stopped");
    return 0;
  }
  int vm_frame = frame_id > 0 ? s->vm->nframes - frame_id : s->vm->nframes - 1;
  if (vm_frame < 0 || vm_frame >= s->vm->nframes) {
    out->ok = 0;
    out->error = por_strdup("invalid stack frame");
    return 0;
  }
  s->in_evaluate++;
  int rc = dbg_eval_in_frame(s, vm_frame, expr, allow_statements, out);
  s->in_evaluate--;
  /* A composite result (list/map/record/module/closure/error) gets a real
   * variables reference so DAP clients can expand it. describe_value
   * roots the value (via ref_add) before formatting it, and no VM
   * allocation happens between the evaluator dropping its temporary roots
   * and this call, so the value cannot be collected in between. */
  if (rc == 0 && out->ok && out->has_value) {
    Desc d = describe_value(s, vm_frame, out->result_value, NULL);
    out->variables_ref = d.ref;
    free(d.value);
    free(d.type);
  }
  return rc;
}

int dbg_session_set_variable(DbgSession *s, int ref, const char *name,
                             const char *value_expr, DbgEvalResult *out) {
  memset(out, 0, sizeof *out);
  if (!s->vm || !s->paused) {
    out->error = por_strdup("the program is not stopped");
    return 0;
  }
  VarRef *r = ref_find(s, ref);
  if (!r) {
    out->error = por_strdup("stale variables reference");
    return 0;
  }
  int vm_frame = r->vm_frame;
  /* The variable is addressed by the expression path recorded when the
   * container was listed: "i" for a scope variable, "xs[2]" for a list
   * element, "p.x" for a record field. Evaluating `set <path> to <expr>.`
   * in the frame therefore assigns through the program's own semantics
   * (and the synthetic evaluator copies frame locals back into their
   * live slots; locals/globals reachable by name are updated in place). */
  Buf stmt;
  buf_init(&stmt);
  if (r->kind == 2) {
    /* Child of a value reference: the parent's path plus the child's
     * accessor as listed ("[2]", "[\"k\"]" or ".x"). Locate the child by
     * its display name so the accessor is exactly the one shown. */
    if (!r->label || !r->label[0]) {
      buf_free(&stmt);
      out->error = por_strdup("this value cannot be assigned to");
      return 0;
    }
    DbgVarList children;
    dbg_varlist_init(&children);
    collect_value_children(s, r->vm_frame, r->value, &children, NULL);
    const char *acc = NULL;
    for (int i = 0; i < children.n; i++)
      if (children.items[i].name && strcmp(children.items[i].name, name) == 0) {
        acc = children.items[i].eval_name;
        break;
      }
    Buf path;
    buf_init(&path);
    buf_puts(&path, r->label);
    if (acc) buf_puts(&path, acc);
    int found = acc != NULL;
    dbg_varlist_free(&children);
    if (!found) {
      buf_free(&path);
      buf_free(&stmt);
      out->error = por_strdup("no such field or element");
      return 0;
    }
    buf_printf(&stmt, "set %s to %s.", path.data ? path.data : "", value_expr);
    buf_free(&path);
  } else {
    /* Scope reference: find the named variable visible in the frame. */
    EvalVar var;
    if (!dbg_eval_find_var(s, vm_frame, name, &var)) {
      out->error = por_strdup("no such variable in this frame");
      return 0;
    }
    int is_fix = var.is_fix;
    dbg_eval_free_var(&var);
    if (is_fix) {
      out->error = por_strdup("this variable is declared with 'fix' and cannot be changed");
      return 0;
    }
    buf_printf(&stmt, "set %s to %s.", name, value_expr);
  }
  s->in_evaluate++;
  int rc = dbg_eval_in_frame(s, vm_frame, stmt.data ? stmt.data : "", 1, out);
  s->in_evaluate--;
  buf_free(&stmt);
  return rc;
}

/* ================= VM statistics ======================================= */

void dbg_session_vm_stats(DbgSession *s, DbgVarList *out) {
  dbg_varlist_init(out);
  VM *vm = s->vm;
  if (!vm) return;
  char buf[128];
  size_t nobjs = 0;
  for (Obj *o = vm->objects; o; o = o->next) nobjs++;
#define STAT_INT(label, val) do { \
    snprintf(buf, sizeof buf, "%lld", (long long)(val)); \
    vl_push(out, label, buf, "Int", 0, NULL); \
  } while (0)
  STAT_INT("frames", vm->nframes);
  STAT_INT("frame_limit", VM_MAX_FRAMES);
  STAT_INT("operand_stack_depth", vm->top);
  STAT_INT("operand_stack_capacity", vm->stack_cap);
  STAT_INT("heap_bytes_allocated", (long long)vm->bytes_alloc);
  STAT_INT("heap_next_gc_threshold", (long long)vm->next_gc);
  STAT_INT("heap_objects", (long long)nobjs);
  vl_push(out, "gc_stress_mode", vm->gc_stress ? "true" : "false", "Bool", 0, NULL);
  STAT_INT("modules", vm->n_mods);
  if (vm->im) {
    STAT_INT("image_protos", vm->im->n_protos);
    STAT_INT("image_constants", vm->im->n_consts);
    STAT_INT("image_records", vm->im->n_records);
  }
#undef STAT_INT
}

/* ================= disassembly / sources =============================== */

static void const_text(Image *im, int idx, Buf *b) {
  if (idx < 0 || idx >= im->n_consts) {
    buf_puts(b, "<bad const>");
    return;
  }
  Const *c = &im->consts[idx];
  switch (c->kind) {
    case C_INT: buf_printf(b, "%" PRId64, (long long)c->i); break;
    case C_NUM: buf_printf(b, "%g", c->n); break;
    case C_STR: {
      buf_putc(b, '"');
      for (int i = 0; i < c->slen; i++) {
        unsigned char ch = (unsigned char)c->s[i];
        if (ch == '"' || ch == '\\') buf_putc(b, '\\');
        if (ch == '\n') { buf_puts(b, "\\n"); continue; }
        if (ch == '\t') { buf_puts(b, "\\t"); continue; }
        if (ch < 0x20) { buf_printf(b, "\\u%04x", ch); continue; }
        buf_putc(b, (char)ch);
      }
      buf_putc(b, '"');
      break;
    }
    default: break;
  }
}

static void disasm_one_insn(Image *im, const Proto *p, int off, Buf *b) {
  const uint8_t *c = p->code;
  uint8_t op = c[off];
  if (op >= OP_COUNT || op == OP_IR_LABEL || op == OP_IR_CAP) {
    buf_printf(b, "?? 0x%02x", op);
    return;
  }
  buf_printf(b, "%-16s", op_name((OpCode)op));
  switch (op) {
    case OP_PUSH_INT: case OP_PUSH_FLOAT: case OP_PUSH_STR:
    case OP_PUSH_NATIVE: case OP_FIELD_GET: case OP_FIELD_SET: {
      uint16_t k = (uint16_t)(c[off + 1] | (c[off + 2] << 8));
      buf_printf(b, " %d ; ", k);
      const_text(im, k, b);
      break;
    }
    case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_CELL:
    case OP_STORE_CELL: case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
    case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
    case OP_NEW_RECORD: case OP_NEW_LIST: case OP_NEW_MAP: {
      uint16_t k = (uint16_t)(c[off + 1] | (c[off + 2] << 8));
      buf_printf(b, " %d", k);
      break;
    }
    case OP_PUSH_MODULE: {
      uint16_t k = (uint16_t)(c[off + 1] | (c[off + 2] << 8));
      buf_printf(b, " %d ; %s", k, k < im->n_modules ? im->modules[k].name : "?");
      break;
    }
    case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
    case OP_ITER_NEXT: case OP_PUSH_TRY: {
      int32_t rel = (int32_t)((uint32_t)c[off + 1] | ((uint32_t)c[off + 2] << 8) |
                              ((uint32_t)c[off + 3] << 16) | ((uint32_t)c[off + 4] << 24));
      buf_printf(b, " %d -> %d", rel, off + 5 + rel);
      break;
    }
    case OP_CALL:
      buf_printf(b, " argc=%d", c[off + 1]);
      break;
    case OP_MAKE_CLOSURE: {
      uint16_t pidx = (uint16_t)(c[off + 1] | (c[off + 2] << 8));
      int nc = c[off + 3];
      buf_printf(b, " proto=%d cells=%d", pidx, nc);
      int o = off + 4;
      for (int k = 0; k < nc; k++) {
        uint8_t src = c[o];
        int32_t idx = (int32_t)(uint16_t)(c[o + 1] | (c[o + 2] << 8));
        buf_printf(b, " [%s %d]", src == 0 ? "local" : "upval", idx);
        o += 3;
      }
      break;
    }
    default:
      break;
  }
}

/* Parse "<proto>:<offset>" into its parts. */
static void parse_insn_ref(const char *ref, int *proto, int *off) {
  *proto = 0;
  *off = 0;
  if (!ref || !*ref) return;
  const char *colon = strchr(ref, ':');
  if (colon) {
    *proto = atoi(ref);
    *off = atoi(colon + 1);
  } else {
    *proto = atoi(ref);
  }
}

int dbg_session_disassemble(DbgSession *s, const char *instruction_ref,
                            long long byte_offset, long long insn_offset,
                            int count, DbgInsn **out) {
  *out = NULL;
  if (!s->im || count <= 0) return 0;
  if (count > 1000) count = 1000;
  int proto = 0, off = 0;
  parse_insn_ref(instruction_ref, &proto, &off);
  if (proto < 0 || proto >= s->im->n_protos) return 0;
  Proto *p = &s->im->protos[proto];
  int body_end = p->code_len;
  if (body_end <= 0) return 0;
  off += (int)byte_offset;
  if (insn_offset != 0) {
    /* walk to the instruction nearest after/before off and shift */
    int cur = 0;
    while (cur < body_end) {
      int n = dbg_insn_next(p, cur);
      if (n < 0) break;
      if (n > off) break;
      cur = n;
    }
    off = cur;
    for (long long i = 0; i < insn_offset; i++) {
      int n = dbg_insn_next(p, off);
      if (n < 0 || n >= body_end) break;
      off = n;
    }
    for (long long i = 0; i < -insn_offset; i++) {
      /* step back: find the largest instruction boundary < off */
      int prev = -1;
      for (int o = 0; o < off;) {
        int n = dbg_insn_next(p, o);
        if (n < 0) break;
        prev = o;
        o = n;
      }
      if (prev < 0) break;
      off = prev;
    }
  }
  if (off < 0) off = 0;
  /* snap to the instruction boundary containing off */
  int cur = 0, found = 0;
  while (cur >= 0 && cur < body_end) {
    int n = dbg_insn_next(p, cur);
    if (n < 0) break;
    if (cur == off || (off > cur && off < n)) {
      off = cur;
      found = 1;
      break;
    }
    cur = n;
  }
  if (!found) return 0;
  DbgInsn *arr = calloc((size_t)count, sizeof(DbgInsn));
  int n = 0;
  int o = off;
  while (n < count && o >= 0 && o < body_end) {
    int next = dbg_insn_next(p, o);
    if (next < 0) break;
    DbgInsn *di = &arr[n];
    di->proto_idx = proto;
    di->offset = o;
    di->next_offset = next;
    di->line = dbg_proto_line(p, o);
    di->bytes = dbg_base64(p->code + o, (size_t)(next - o));
    Buf b;
    buf_init(&b);
    disasm_one_insn(s->im, p, o, &b);
    di->text = buf_take(&b);
    char sym[160];
    snprintf(sym, sizeof sym, "%s+%d", p->name ? p->name : "?", o);
    di->symbol = por_strdup(sym);
    DbgFunc *df = dbg_info_find(s->info, proto);
    if (df && df->file) {
      if (strncmp(df->file, "std:", 4) == 0 || df->file[0] == '<') {
        di->source_name = por_strdup(df->file);
      } else {
        di->file = dbg_path_normalize(df->file);
        di->source_name = por_strdup(df->file);
      }
    }
    n++;
    o = next;
  }
  *out = arr;
  return n;
}

int dbg_session_sources(DbgSession *s, char ***paths, int *n) {
  *paths = NULL;
  *n = 0;
  if (!s->im || !s->info) return 0;
  char **arr = NULL;
  int cnt = 0, cap = 0;
  for (int i = 0; i < s->im_n_protos; i++) {
    DbgFunc *df = dbg_info_find(s->info, i);
    if (!df || !df->file) continue;
    char *name;
    if (strncmp(df->file, "std:", 4) == 0 || df->file[0] == '<')
      name = por_strdup(df->file);
    else
      name = dbg_path_normalize(df->file);
    int dup = 0;
    for (int j = 0; j < cnt; j++)
      if (strcmp(arr[j], name) == 0) {
        dup = 1;
        break;
      }
    if (dup) {
      free(name);
      continue;
    }
    if (cnt == cap) {
      cap = cap ? cap * 2 : 8;
      arr = realloc(arr, sizeof(char *) * (size_t)cap);
    }
    arr[cnt++] = name;
  }
  *paths = arr;
  *n = cnt;
  return cnt;
}

char *dbg_session_source_text(DbgSession *s, const char *path_or_name,
                              char **resolved_name) {
  (void)s;
  if (resolved_name) *resolved_name = NULL;
  if (!path_or_name) return NULL;
  if (strncmp(path_or_name, "std:", 4) == 0) {
    const char *nm = path_or_name + 4;
    for (int i = 0; por_stdlib_sources[i].name; i++)
      if (strcmp(por_stdlib_sources[i].name, nm) == 0) {
        if (resolved_name) *resolved_name = por_strdup(path_or_name);
        return por_strdup(por_stdlib_sources[i].src);
      }
    return NULL;
  }
  char *norm = dbg_path_normalize(path_or_name);
  size_t len = 0;
  char *text = fs_read_file(norm, &len);
  if (!text) {
    free(norm);
    return NULL;
  }
  if (resolved_name) *resolved_name = norm;
  else free(norm);
  return text;
}

/* ================= stepping state ====================================== */

static void clear_step(DbgSession *s) {
  s->step_mode = DBG_STEP_NONE;
  s->step_depth = 0;
  s->step_line = 0;
  s->step_mod = -1;
  s->step_nip = 0;
  s->step_from_call = 0;
}

static void drop_eval_protos(DbgSession *s) {
  if (!s->im) return;
  for (int i = s->im_n_protos; i < s->im->n_protos; i++) {
    Proto *p = &s->im->protos[i];
    free(p->code);
    free(p->line_off);
    free(p->line_val);
    free(p->param_names);
    memset(p, 0, sizeof *p);
  }
  s->im->n_protos = s->im_n_protos;
}

void dbg_session_drop_eval_protos(DbgSession *s) { drop_eval_protos(s); }

/* ================= hooks =============================================== */

static void poll_frontend(DbgSession *s) {
  if (s->fe.poll) s->fe.poll(s->fe.ud);
}

static void hook_output(void *ud, VM *vm, int is_err, const char *str, int len) {
  (void)vm;
  DbgSession *s = ud;
  if (s->fe.output)
    s->fe.output(s->fe.ud, str, len, is_err ? DBG_OUT_STDERR : DBG_OUT_STDOUT);
}

static int handle_stop(DbgSession *s, DbgStopReason reason, DbgBreakpoint *bp,
                       int vm_frame, int in_tick, int is_exception,
                       const char *exc_kind, const char *exc_msg,
                       int will_be_caught);

/* Check the condition / hit condition and log message of `b`. Returns 1
 * when the debugger should stop on it. May emit logpoint output. */
static int bp_should_stop(DbgSession *s, DbgBreakpoint *b, int vm_frame) {
  if (b->hit_condition && *b->hit_condition) {
    const char *hc = b->hit_condition;
    while (*hc == ' ' || *hc == '\t') hc++;
    long target;
    char op;
    if (*hc == '>' || *hc == '=' || *hc == '%') {
      op = *hc++;
      if (op == '>' && *hc == '=') hc++;
      while (*hc == ' ') hc++;
      target = atol(hc);
    } else {
      op = '=';
      target = atol(hc);
    }
    b->hits++;
    if (op == '>' && !(b->hits >= target)) return 0;
    if (op == '=' && b->hits != target) return 0;
    if (op == '%' && (target <= 0 || (b->hits % target) != 0)) return 0;
  } else {
    b->hits++;
  }
  if (b->condition && *b->condition) {
    int mark;
    dbg_session_root_mark(s, &mark);
    s->in_evaluate++;
    DbgEvalResult r;
    int rc = dbg_eval_condition(s, vm_frame, b->condition, &r);
    s->in_evaluate--;
    dbg_session_root_restore(s, mark);
    int take = 0;
    if (rc == 0 && r.ok) take = (r.value && strcmp(r.value, "true") == 0);
    else if (!b->cond_error_reported) {
      b->cond_error_reported = 1;
      Buf msg;
      buf_init(&msg);
      buf_printf(&msg, "breakpoint %d condition '%s' failed: %s\n", b->id,
                 b->condition, r.error ? r.error : "must be Bool");
      if (s->fe.output)
        s->fe.output(s->fe.ud, msg.data ? msg.data : "", (int)msg.len, DBG_OUT_CONSOLE);
      buf_free(&msg);
    }
    dbg_eval_result_free(&r);
    if (!take) return 0;
  }
  if (b->log_message && *b->log_message) {
    Buf out;
    buf_init(&out);
    const char *p = b->log_message;
    while (*p) {
      if (*p == '{') {
        const char *e = strchr(p, '}');
        if (!e) {
          buf_putc(&out, *p++);
          continue;
        }
        char expr[512];
        size_t n = (size_t)(e - p - 1);
        if (n >= sizeof expr) n = sizeof expr - 1;
        memcpy(expr, p + 1, n);
        expr[n] = 0;
        int mark;
        dbg_session_root_mark(s, &mark);
        s->in_evaluate++;
        DbgEvalResult r;
        dbg_eval_in_frame(s, vm_frame, expr, 0, &r);
        s->in_evaluate--;
        dbg_session_root_restore(s, mark);
        if (r.ok && r.value) buf_puts(&out, r.value);
        else buf_puts(&out, r.error ? r.error : "<error>");
        dbg_eval_result_free(&r);
        p = e + 1;
      } else {
        buf_putc(&out, *p++);
      }
    }
    buf_putc(&out, '\n');
    if (s->fe.output)
      s->fe.output(s->fe.ud, out.data ? out.data : "", (int)out.len, DBG_OUT_CONSOLE);
    buf_free(&out);
    return 0;
  }
  return 1;
}

/* Is `ip` the first instruction of its source line in proto `p`? */
static int is_line_start(const Proto *p, int ip) {
  int ln = dbg_proto_line(p, ip);
  if (ln <= 0) return 0;
  for (int o = 0; o < ip;) {
    if (dbg_proto_line(p, o) == ln) return 0;
    int n = dbg_insn_next(p, o);
    if (n <= o) break;
    o = n;
  }
  return 1;
}

/* Find the breakpoint applicable at the top frame's current instruction. */
static DbgBreakpoint *bp_check(DbgSession *s, int top) {
  VM *vm = s->vm;
  Frame *f = &vm->frames[top];
  int pidx = (int)(f->proto - vm->im->protos);
  int ip = f->ip;
  for (int i = 0; i < s->n_bps; i++) {
    DbgBreakpoint *b = &s->bps[i];
    if (!b->verified || b->proto_idx != pidx) continue;
    int match = 0;
    if (b->is_instruction) match = (ip == b->inst_off);
    else if (b->is_function) match = (ip == 0);
    else match = (dbg_proto_line(f->proto, ip) == b->actual_line && is_line_start(f->proto, ip));
    if (!match) continue;
    if (bp_should_stop(s, b, top)) return b;
  }
  return NULL;
}

/* The stepping state machine. Called for every instruction in tick() when
 * step_mode != NONE. Returns 1 when we should stop before this
 * instruction, 0 to keep executing. */
static int step_should_stop(DbgSession *s, int nframes, Frame *f) {
  int depth = nframes;
  int mod = f->mod ? f->mod->idx : -1;
  int ip = f->ip;
  switch (s->step_mode) {
    case DBG_STEP_INSTR:
      /* every instruction, any frame */
      return 1;
    case DBG_STEP_IN:
      if (depth > s->step_depth && ip == 0) return 1;
      if (depth == s->step_depth && mod == s->step_mod && is_line_start(f->proto, ip) &&
          dbg_proto_line(f->proto, ip) != s->step_line)
        return 1;
      if (depth < s->step_depth && mod == s->step_mod && is_line_start(f->proto, ip))
        return 1;
      return 0;
    case DBG_STEP_OVER:
      if (depth < s->step_depth) {
        /* the called frame has returned into its caller */
        return 1;
      }
      if (depth == s->step_depth && mod == s->step_mod &&
          is_line_start(f->proto, ip) &&
          !(dbg_proto_line(f->proto, ip) == s->step_line && ip != s->step_ips[0])) {
        /* stop on the first instruction of a different line. When the
         * current line resumes after a call, the instruction is not the
         * first one for its line, so the line check above (against
         * s->step_line) is correct: we only stop once the line changes. */
        if (dbg_proto_line(f->proto, ip) != s->step_line) return 1;
      }
      return 0;
    case DBG_STEP_OUT:
      if (depth < s->step_depth) return 1;
      return 0;
    default:
      return 0;
  }
}

static void hook_tick(void *ud, VM *vm) {
  DbgSession *s = ud;
  if (s->in_evaluate) return;
  if (vm->nframes <= vm->start_depth) return;
  if ((++s->poll_counter & 0x3ff) == 0) poll_frontend(s);

  if (s->terminate_requested) {
    vm->exit_requested = 1;
    vm->exit_code = s->terminate_exit;
    return;
  }
  if (s->restart_requested) {
    vm->nframes = vm->start_depth;
    return;
  }

  int top = vm->nframes - 1;
  Frame *f = &vm->frames[top];

  if (s->pause_requested) {
    s->pause_requested = 0;
    if (handle_stop(s, DBG_STOP_PAUSE, NULL, top, 1, 0, NULL, NULL, 0)) return;
    if (vm->nframes <= vm->start_depth) return;
    top = vm->nframes - 1;
    f = &vm->frames[top];
  }

  if (s->stop_on_entry) {
    s->stop_on_entry = 0;
    if (handle_stop(s, DBG_STOP_ENTRY, NULL, top, 1, 0, NULL, NULL, 0)) return;
    if (vm->nframes <= vm->start_depth) return;
    top = vm->nframes - 1;
    f = &vm->frames[top];
  }

  if (s->step_mode != DBG_STEP_NONE && step_should_stop(s, vm->nframes, f)) {
    if (handle_stop(s, DBG_STOP_STEP, NULL, top, 1, 0, NULL, NULL, 0)) return;
    if (vm->nframes <= vm->start_depth) return;
    top = vm->nframes - 1;
    f = &vm->frames[top];
  }

  if (s->n_bps > 0) {
    DbgBreakpoint *bp = bp_check(s, top);
    if (bp) {
      if (handle_stop(s, DBG_STOP_BREAKPOINT, bp, top, 1, 0, NULL, NULL, 0)) return;
    }
  }
}

static void hook_unwind(void *ud, VM *vm) {
  DbgSession *s = ud;
  if (s->in_evaluate) return;
  if (vm->nframes <= vm->start_depth) return;
  if (!s->exc_uncaught && !s->exc_raised) return;
  int caught = 0;
  for (int fi = vm->nframes - 1; fi >= vm->start_depth; fi--)
    if (vm->frames[fi].ntries > 0) {
      caught = 1;
      break;
    }
  if (caught && !s->exc_raised) return;
  if (!caught && !s->exc_uncaught) return;
  char kindbuf[128] = "error", msgbuf[1024] = "";
  Value ev = vm->error_val;
  if (is_obj(ev, OBJ_ERROR)) {
    ErrObj *e = (ErrObj *)ev.o;
    if (is_obj(e->kind, OBJ_STR)) {
      Str *k = (Str *)e->kind.o;
      snprintf(kindbuf, sizeof kindbuf, "%.*s", k->len, k->bytes);
    }
    if (is_obj(e->message, OBJ_STR)) {
      Str *m = (Str *)e->message.o;
      snprintf(msgbuf, sizeof msgbuf, "%.*s", m->len, m->bytes);
    }
  }
  int top = vm->nframes - 1;
  /* At unwind time f->ip is already just past the raising instruction;
   * handle_stop expects the in_tick convention (f->ip = current). Report
   * the raising instruction explicitly. */
  int saved_ip = vm->frames[top].ip;
  vm->frames[top].ip = saved_ip - 1;
  handle_stop(s, DBG_STOP_EXCEPTION, NULL, top, 1, 1, kindbuf, msgbuf, caught);
  vm->frames[top].ip = saved_ip;
  if (s->terminate_requested || s->restart_requested) {
    vm->exit_requested = 1;
    vm->exit_code = s->terminate_exit;
  }
}

/* Called from hook handlers. Returns 1 to abandon the run. */
static int handle_stop(DbgSession *s, DbgStopReason reason, DbgBreakpoint *bp,
                       int vm_frame, int in_tick, int is_exception,
                       const char *exc_kind, const char *exc_msg,
                       int will_be_caught) {
  VM *vm = s->vm;
  clear_stop_info(s);
  s->stop.reason = reason;
  s->stop.bp_id = bp ? bp->id : 0;
  s->stop.is_exception = is_exception;
  if (is_exception) {
    s->stop.exc_kind = por_strdup(exc_kind ? exc_kind : "error");
    s->stop.exc_message = por_strdup(exc_msg ? exc_msg : "");
    s->stop.exc_will_be_caught = will_be_caught;
  }
  fill_stop_location(s, &s->stop, vm_frame, in_tick);
  s->have_stop = 1;
  s->paused = 1;
  /* A stop ends any in-progress step; the frontend sets the next one. */
  clear_step(s);

  if (s->fe.stopped) s->fe.stopped(s->fe.ud, &s->stop);
  DbgWaitResult wr = DBG_WAIT_RESUME;
  if (s->fe.wait) wr = s->fe.wait(s->fe.ud);
  s->paused = 0;
  refs_clear(s);
  drop_eval_protos(s);
  if (s->fe.continued) s->fe.continued(s->fe.ud);

  int abandon = 0;
  if (wr == DBG_WAIT_TERMINATE || s->terminate_requested) {
    vm->exit_requested = 1;
    vm->exit_code = s->terminate_exit;
    abandon = 1;
  } else if (wr == DBG_WAIT_RESTART || s->restart_requested) {
    vm->nframes = vm->start_depth;
    for (int i = 0; i < s->n_bps; i++) s->bps[i].hits = 0;
    abandon = 1;
  }
  return abandon;
}

/* ================= resume API ========================================== */

static void snapshot_step_state(DbgSession *s, DbgStepMode mode) {
  VM *vm = s->vm;
  clear_step(s);
  s->step_mode = mode;
  if (!vm || vm->nframes <= vm->start_depth) {
    s->step_depth = 0;
    return;
  }
  int top = vm->nframes - 1;
  Frame *f = &vm->frames[top];
  s->step_depth = vm->nframes;
  s->step_mod = f->mod ? f->mod->idx : -1;
  /* A stop inside the tick hook leaves f->ip on the instruction that is
   * about to execute; that instruction is the current source line (the same
   * convention fill_stop_location uses with in_tick=1). */
  s->step_line = dbg_proto_line(f->proto, f->ip);
  s->step_ips[0] = f->ip;
  s->step_nip = 1;
}

void dbg_session_set_frontend(DbgSession *s, const DbgFrontend *fe) {
  if (fe) {
    s->fe = *fe;
    s->has_fe = 1;
  } else {
    memset(&s->fe, 0, sizeof s->fe);
    s->has_fe = 0;
  }
}

void dbg_session_resume_continue(DbgSession *s) {
  s->resume_gen++;
  s->pause_requested = 0;
  clear_step(s);
}

void dbg_session_resume_step(DbgSession *s, DbgStepMode mode) {
  s->resume_gen++;
  s->pause_requested = 0;
  snapshot_step_state(s, mode);
}

void dbg_session_request_pause(DbgSession *s) {
  if (!s->paused) s->pause_requested = 1;
}

void dbg_session_request_terminate(DbgSession *s, int exit_code) {
  s->terminate_requested = 1;
  s->terminate_exit = exit_code;
}

void dbg_session_request_restart(DbgSession *s) {
  s->restart_requested = 1;
  /* While running, hook_tick notices and unwinds; while stopped, the wait
   * loop sees restart_requested and returns DBG_WAIT_RESTART. */
}

void dbg_session_set_stop_on_entry(DbgSession *s, int on) { s->stop_on_entry = on; }
int dbg_session_is_stopped(DbgSession *s) { return s->paused; }
int dbg_session_is_running(DbgSession *s) { return !s->paused && !s->finished; }

const DbgStopInfo *dbg_session_stop_info(DbgSession *s) {
  return s->have_stop ? &s->stop : NULL;
}

/* ================= lifecycle =========================================== */

DbgSession *dbg_session_new(void) {
  DbgSession *s = por_calloc(1, sizeof(DbgSession));
  s->info = dbg_info_new();
  return s;
}

void dbg_session_free(DbgSession *s) {
  if (!s) return;
  drop_eval_protos(s);
  refs_clear(s); /* before the VM (and its debugger root array) goes away */
  if (s->vm) vm_destroy(s->vm);
  s->vm = NULL;
  clear_step(s);
  clear_stop_info(s);
  for (int i = 0; i < s->n_bps; i++) free_bp_fields(&s->bps[i]);
  free(s->bps);
  free(s->refs);
  if (s->eval_arena_init) arena_free(&s->eval_arena);
  if (s->cs_init_done) cs_free(&s->cs);
  dbg_info_free(s->info);
  free(s->program_path);
  free(s->program_norm);
  free(s->program_dir);
  free(s->stdin_path);
  free(s->input_text);
  if (s->prog_in_opened) fclose(s->prog_in_opened);
  free(s);
}

int dbg_session_set_program(DbgSession *s, const char *path,
                            const char *stdin_path, char **err) {
  if (err) *err = NULL;
  if (!path || !*path) {
    if (err) *err = por_strdup("no program file given");
    return -1;
  }
  size_t plen = strlen(path);
  if (plen > 4 && strcmp(path + plen - 4, ".pbc") == 0) {
    if (err)
      *err = por_strdup("debugging compiled .pbc files is not supported; debug the .pooria source");
    return -1;
  }
  char *norm = dbg_path_normalize(path);
  if (!fs_is_file(norm)) {
    if (err) {
      Buf b;
      buf_init(&b);
      buf_printf(&b, "cannot open program '%s': no such file", path);
      *err = buf_take(&b);
    }
    free(norm);
    return -1;
  }
  free(s->program_path);
  free(s->program_norm);
  free(s->program_dir);
  s->program_path = por_strdup(path);
  s->program_norm = norm;
  s->program_dir = fs_dirname(norm);
  free(s->stdin_path);
  s->stdin_path = stdin_path ? por_strdup(stdin_path) : NULL;
  return 0;
}

void dbg_session_set_input_text(DbgSession *s, const char *text) {
  free(s->input_text);
  s->input_text = text ? por_strdup(text) : NULL;
}

void dbg_session_set_use_stdin(DbgSession *s, int use) { s->use_stdin = use; }

static void reset_program_state(DbgSession *s) {
  drop_eval_protos(s);
  if (s->vm) {
    vm_destroy(s->vm);
    s->vm = NULL;
    s->hooks_attached = 0;
  }
  refs_clear(s);
  s->next_ref = 0;
  clear_step(s);
  clear_stop_info(s);
}

static void cs_reset(DbgSession *s) {
  if (s->cs_init_done) cs_free(&s->cs);
  cs_init(&s->cs);
  s->cs_init_done = 1;
  s->compiled = 0;
  s->im = NULL;
  s->im_n_protos = 0;
  s->im_n_consts = 0;
  if (s->eval_arena_init) {
    arena_free(&s->eval_arena);
    s->eval_arena_init = 0;
  }
  dbg_info_free(s->info);
  s->info = dbg_info_new();
  s->cs.dbg_info = s->info;
  s->cs.dbg_collect = dbg_info_collect;
}

int dbg_session_compile(DbgSession *s, char **err) {
  if (err) *err = NULL;
  if (!s->program_norm) {
    if (err) *err = por_strdup("no program configured");
    return -1;
  }
  cs_reset(s);
  char *cerr = NULL;
  Image *im = cs_compile_file(&s->cs, s->program_norm, &cerr);
  if (!im) {
    Buf b;
    buf_init(&b);
    if (s->cs.errs.len == 0) {
      buf_printf(&b, "pooria: %s\n", cerr ? cerr : "compilation failed");
    } else {
      for (int i = 0; i < s->cs.errs.len; i++) {
        Diag *d = &s->cs.errs.items[i];
        buf_printf(&b, "%s:%d:%d: error: %s\n", d->file ? d->file : s->program_path,
                   d->line, d->col, d->msg);
      }
    }
    if (err) *err = buf_take(&b);
    else buf_free(&b);
    free(cerr);
    return -1;
  }
  free(cerr);
  s->im = im;
  s->im_n_protos = im->n_protos;
  s->im_n_consts = im->n_consts;
  s->compiled = 1;
  dbg_session_resolve_breakpoints(s);
  return 0;
}

int dbg_session_prepare(DbgSession *s, char **err) {
  if (err) *err = NULL;
  reset_program_state(s);
  if (!s->compiled || !s->im) {
    if (dbg_session_compile(s, err) != 0) return -1;
  }
  char *verr = NULL;
  VM *vm = vm_create(s->im, &verr);
  if (!vm) {
    if (err) *err = verr ? verr : por_strdup("vm init failed");
    else free(verr);
    return -1;
  }
  if (s->prog_in_opened) {
    fclose(s->prog_in_opened);
    s->prog_in_opened = NULL;
    s->prog_in = NULL;
  }
  if (s->stdin_path) {
    FILE *f = fopen(s->stdin_path, "rb");
    if (f) {
      s->prog_in = f;
      s->prog_in_opened = f;
    }
  }
  if (!s->prog_in && s->input_text) {
    char *tmp = fs_temp_file();
    if (tmp) {
      fs_write_file(tmp, s->input_text, strlen(s->input_text));
      FILE *f = fopen(tmp, "rb");
      fs_remove_file(tmp);
      free(tmp);
      if (f) {
        s->prog_in = f;
        s->prog_in_opened = f;
      }
    }
  }
  if (!s->prog_in && s->use_stdin) s->prog_in = stdin;
  if (s->prog_in) vm->in = s->prog_in;
  s->vm = vm;
  s->hooks.ud = s;
  s->hooks.tick = hook_tick;
  s->hooks.unwind = hook_unwind;
  s->hooks.output = hook_output;
  vm->dbg = &s->hooks;
  s->hooks_attached = 1;
  s->resume_gen = 0;
  s->paused = 0;
  s->finished = 0;
  s->terminate_requested = 0;
  s->restart_requested = 0;
  s->pause_requested = 0;
  s->exit_code = 0;
  s->had_error = 0;
  for (int i = 0; i < s->n_bps; i++) s->bps[i].hits = 0;
  clear_step(s);
  dbg_session_resolve_breakpoints(s);
  return 0;
}

static void emit_error_output(DbgSession *s, const char *text) {
  if (s->fe.output) s->fe.output(s->fe.ud, text, (int)strlen(text), DBG_OUT_STDERR);
}

int dbg_session_run(DbgSession *s, int *had_error) {
  if (had_error) *had_error = 0;
  int final_code = 0, final_had_error = 0;
  for (;;) {
    char *err = NULL;
    if (dbg_session_prepare(s, &err) != 0) {
      Buf b;
      buf_init(&b);
      buf_printf(&b, "%s", err ? err : "pooria: failed to start\n");
      emit_error_output(s, b.data ? b.data : "");
      buf_free(&b);
      free(err);
      final_code = 1;
      final_had_error = 1;
      break;
    }
    /* Keep program output on the debuggee's own streams only through the
     * hook: vm->out defaults to stdout, which in DAP mode is the protocol
     * channel. Route it to the hook by leaving vm->out unused for print
     * (n_print goes through dbg_vm_output); input() reads vm->in. */
    char *runerr = NULL;
    int rc = vm_run_program(s->vm, &runerr);
    if (rc != 0) {
      final_had_error = 1;
      Buf b;
      buf_init(&b);
      buf_printf(&b, "pooria: uncaught error: %s\n", runerr ? runerr : "runtime error");
      emit_error_output(s, b.data ? b.data : "");
      buf_free(&b);
      final_code = 1;
    } else if (s->vm && s->vm->exit_requested) {
      final_code = s->vm->exit_code;
    }
    free(runerr);
    s->exit_code = final_code;
    s->had_error = final_had_error;
    if (s->terminate_requested) {
      final_code = s->terminate_exit;
      s->exit_code = final_code;
      s->terminate_requested = 0;
      break;
    }
    if (s->restart_requested) {
      s->restart_requested = 0;
      final_code = 0;
      final_had_error = 0;
      /* drop cached compilation so edited source is re-read */
      s->compiled = 0;
      s->im = NULL;
      continue;
    }
    break;
  }
  s->finished = 1;
  if (had_error) *had_error = final_had_error;
  if (s->fe.terminated) s->fe.terminated(s->fe.ud, final_code, final_had_error);
  return final_code;
}

Image *dbg_session_image(DbgSession *s) { return s->im; }
struct DbgInfo *dbg_session_info(DbgSession *s) { return s->info; }
VM *dbg_session_vm(DbgSession *s) { return s->vm; }
const char *dbg_session_program_path(DbgSession *s) { return s->program_path; }
int dbg_session_exit_code(DbgSession *s) { return s->exit_code; }
