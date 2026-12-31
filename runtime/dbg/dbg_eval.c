/* Debugger expression / statement evaluation (see dbg_eval.h).
 *
 * The text is parsed with the POORIA parser and analyzed with the POORIA
 * semantics analyzer (sema_eval_snippet) as the body of a synthetic
 * function belonging to the stopped frame's module, with the frame's
 * visible non-global variables bound as typed parameters. Codegen turns
 * that function into a proto appended to the live image *after*
 * verification, so program code is untouched. The proto is called by the
 * real VM (vm_call_value) with the frame's current values.
 *
 * `set <frame variable> to <expr>` is type-checked as a `let` with the
 * variable's declared type and the resulting value is written back into
 * the frame's live storage (local slot, cell, upvalue cell or global).
 * `set <record field / index> to <expr>` mutates the shared heap object in
 * place and therefore persists across the stop.
 */

#include "dbg_eval.h"
#include "dbg_internal.h"
#include "parser.h"
#include "sema.h"
#include "codegen.h"
#include "source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- helpers ---------------------------------------------------------- */

static void eval_fail(DbgEvalResult *out, const char *fmt, ...) {
  memset(out, 0, sizeof *out);
  out->ok = 0;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  out->error = por_alloc((size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(out->error, (size_t)n + 1, fmt, ap);
  va_end(ap);
}

static char *diags_text(DiagList *errs, int from) {
  Buf b;
  buf_init(&b);
  for (int i = from; i < errs->len; i++) {
    Diag *d = &errs->items[i];
    if (i > from) buf_puts(&b, "\n");
    if (d->msg) buf_puts(&b, d->msg);
  }
  if (b.len == 0) buf_puts(&b, "evaluation failed");
  return buf_take(&b);
}

/* Name of the synthetic binding used for `set <local> to <expr>` writeback.
 * The leading characters make a collision with a program name practically
 * impossible; it is never visible outside a single evaluation. */
#define EVAL_TEMP_NAME "__dbg_eval_value"

static Node *mk_node(Arena *a, NodeKind k, int line, int col) {
  Node *n = arena_alloc(a, sizeof(Node));
  n->kind = k;
  n->line = line;
  n->col = col;
  n->file = "<eval>";
  return n;
}

static int parse_eval_program(DbgSession *s, const char *text,
                              Node **out_prog, DiagList *errs) {
  /* Statements in the debugger prompt are written with the usual POORIA
   * terminating '.', but the console idiom often omits it: add one when
   * the text does not already end in a statement terminator. */
  Buf src;
  buf_init(&src);
  buf_puts(&src, text);
  size_t tl = src.len;
  while (tl > 0 && (src.data[tl - 1] == ' ' || src.data[tl - 1] == '\t' ||
                    src.data[tl - 1] == '\n' || src.data[tl - 1] == '\r'))
    tl--;
  if (tl > 0) src.data[tl] = 0, src.len = tl;
  if (tl == 0 || src.data[tl - 1] != '.') buf_puts(&src, ".");
  char *source_text = buf_take(&src);

  Arena *a = dbg_session_eval_arena(s);
  arena_free(a);
  arena_init(a);
  Source *srcobj = source_from_string("<eval>", source_text);
  Parser p;
  parser_init(&p, srcobj, a, errs);
  Node *prog = parse_program(&p);
  source_free(srcobj);
  free(source_text);
  if (!prog || errs->len > 0) return -1;
  *out_prog = prog;
  return 0;
}

/* ================= evaluation ========================================== */

int dbg_eval_in_frame(DbgSession *s, int vm_frame, const char *text,
                      int allow_statements, DbgEvalResult *out) {
  memset(out, 0, sizeof *out);
  out->ok = 0;
  VM *vm = dbg_session_vm(s);
  Image *im = dbg_session_image(s);
  if (!vm || !im) {
    eval_fail(out, "the program is not running");
    return 0;
  }
  if (!text || !*text) {
    eval_fail(out, "empty expression");
    return 0;
  }
  if (vm_frame < 0 || vm_frame >= vm->nframes) {
    eval_fail(out, "invalid stack frame");
    return 0;
  }
  Frame *fr = &vm->frames[vm_frame];
  int module_idx = fr->mod ? fr->mod->idx : im->entry_module;
  ModuleInfo *mod = dbg_session_module_info(s, module_idx);
  if (!mod) {
    eval_fail(out, "internal: no module information for this frame");
    return 0;
  }

  EvalVar *vars = NULL;
  int nvars = dbg_eval_collect_vars(s, vm_frame, &vars);
  if (nvars < 0) {
    eval_fail(out, "internal: cannot read frame variables");
    return 0;
  }

  DiagList errs;
  diags_init(&errs);
  Node *prog = NULL;
  if (parse_eval_program(s, text, &prog, &errs) != 0) {
    char *msg = diags_text(&errs, 0);
    diags_free(&errs);
    dbg_eval_free_vars(vars, nvars);
    eval_fail(out, "%s", msg);
    free(msg);
    return 0;
  }
  if (!allow_statements) {
    /* Expression context (watch, hover, condition): exactly one
     * expression statement, no declarations or flow control. */
    if (prog->n_items != 1 || prog->items[0]->kind != N_EXPRSTMT) {
      diags_free(&errs);
      dbg_eval_free_vars(vars, nvars);
      eval_fail(out, "expected a single expression");
      return 0;
    }
  }

  /* `set <frame variable> to <expr>.` as the only statement: check it as
   * `let <temp> as <type> be <expr>` against the variable's recorded type,
   * return the (possibly widened) value, and write it back into the
   * frame's live storage after the call. Globals and heap mutations
   * (`set p.x to ...`, `set xs[0] to ...`) keep their native semantics. */
  char *writeback = NULL;
  if (allow_statements && prog->n_items == 1 && prog->items[0]->kind == N_SET &&
      prog->items[0]->a && prog->items[0]->a->kind == N_IDENT) {
    Node *setn = prog->items[0];
    const char *target = setn->a->name;
    int idx = -1;
    for (int i = 0; i < nvars; i++)
      if (strcmp(vars[i].name, target) == 0) {
        idx = i;
        break;
      }
    if (idx >= 0) {
      if (vars[idx].is_fix) {
        diags_free(&errs);
        dbg_eval_free_vars(vars, nvars);
        eval_fail(out, "'%s' is declared with 'fix' and cannot be changed", target);
        return 0;
      }
      Arena *a = dbg_session_eval_arena(s);
      Node *letn = mk_node(a, N_LET, setn->line, setn->col);
      letn->name = arena_strdup(a, EVAL_TEMP_NAME);
      Node *rhs = setn->b;
      letn->a = rhs;
      letn->type = sema_type_from_text(a, vars[idx].type ? vars[idx].type : "Any");
      if (!letn->type) letn->type = sema_type_from_text(a, "Any");
      Node *ret = mk_node(a, N_EXPRSTMT, setn->line, setn->col);
      Node *ident = mk_node(a, N_IDENT, setn->line, setn->col);
      ident->name = arena_strdup(a, EVAL_TEMP_NAME);
      ret->a = ident;
      Node **items = arena_alloc(a, sizeof(Node *) * 2);
      items[0] = letn;
      items[1] = ret;
      prog->items = items;
      prog->n_items = 2;
      writeback = por_strdup(target);
    }
  }

  /* Bind the frame's variables as typed parameters of the synthetic
   * function. A variable whose recorded type is not resolvable in this
   * module falls back to Any (sema_eval_snippet does that per variable). */
  DbgEvalVar *ev = calloc((size_t)(nvars > 0 ? nvars : 1), sizeof(DbgEvalVar));
  for (int i = 0; i < nvars; i++) {
    ev[i].name = vars[i].name;
    ev[i].type = vars[i].type;
    ev[i].is_local = 1;
    ev[i].is_fix = vars[i].is_fix;
    ev[i].slot = 0;
  }
  SemaEnv env;
  memset(&env, 0, sizeof env);
  env.a = dbg_session_eval_arena(s);
  env.errs = &errs;
  Node *fn = NULL;
  int sema_ok = sema_eval_snippet(&env, prog, mod, dbg_session_program_dir(s),
                                  ev, nvars, &fn);
  free(ev);
  if (!sema_ok || !fn || errs.len > 0) {
    char *msg = diags_text(&errs, 0);
    diags_free(&errs);
    free(writeback);
    dbg_eval_free_vars(vars, nvars);
    eval_fail(out, "%s", msg);
    free(msg);
    return 0;
  }

  /* Codegen appends the evaluation proto to the live image. Growing the
   * protos array moves the Proto structs that running VM frames point
   * into, so remember which proto each frame executes by index and fix the
   * frames up if the array had to move. */
  int nfr = vm->nframes;
  int *frame_protos = calloc((size_t)(nfr > 0 ? nfr : 1), sizeof(int));
  for (int i = 0; i < nfr; i++)
    frame_protos[i] = (int)(vm->frames[i].proto - im->protos);
  int reserve_rc = image_reserve_protos(im, 1);
  if (reserve_rc == 0) {
    for (int i = 0; i < nfr; i++)
      vm->frames[i].proto = &im->protos[frame_protos[i]];
  }
  free(frame_protos);
  if (reserve_rc != 0) {
    diags_free(&errs);
    free(writeback);
    dbg_eval_free_vars(vars, nvars);
    eval_fail(out, "out of memory");
    return 0;
  }
  int proto_idx = cg_emit_eval_proto(&env, fn, mod, im);
  if (proto_idx < 0 || errs.len > 0) {
    char *msg = diags_text(&errs, 0);
    diags_free(&errs);
    free(writeback);
    dbg_eval_free_vars(vars, nvars);
    eval_fail(out, "%s", msg);
    free(msg);
    return 0;
  }
  diags_free(&errs);

  /* Root the values we pass and read while the VM runs. */
  int root_mark = vm->n_dbg_roots;
  Closure *cl = closure_new(vm, proto_idx, vm->mod_objs[module_idx], 0);
  vm_dbg_root_push(vm, val_obj((Obj *)cl));
  Value *args = calloc((size_t)(nvars > 0 ? nvars : 1), sizeof(Value));
  for (int i = 0; i < nvars; i++) {
    args[i] = vars[i].value;
    vm_dbg_root_push(vm, vars[i].value);
  }
  char *run_err = NULL;
  Value result = val_nil();
  int rc = vm_call_value(vm, val_obj((Obj *)cl), args, nvars, &result, &run_err);
  free(args);
  if (rc != 0) {
    eval_fail(out, "%s", run_err ? run_err : "runtime error");
    free(run_err);
    vm->n_dbg_roots = root_mark;
    free(writeback);
    dbg_eval_free_vars(vars, nvars);
    return 0;
  }
  free(run_err);
  vm_dbg_root_push(vm, result);

  if (writeback) {
    if (dbg_eval_store_var(s, vm_frame, writeback, result) != 0) {
      vm->n_dbg_roots = root_mark;
      eval_fail(out, "cannot assign to '%s' in the current frame", writeback);
      free(writeback);
      dbg_eval_free_vars(vars, nvars);
      return 0;
    }
  }

  out->ok = 1;
  out->value = dbg_value_display(vm, result);
  out->type = por_strdup(vm_type_name(vm, result));
  out->result_value = result;
  out->has_value = 1;
  vm->n_dbg_roots = root_mark;
  free(writeback);
  dbg_eval_free_vars(vars, nvars);
  return 0;
}

int dbg_eval_condition(DbgSession *s, int vm_frame, const char *expr,
                       DbgEvalResult *out) {
  DbgEvalResult r;
  memset(&r, 0, sizeof r);
  int rc = dbg_eval_in_frame(s, vm_frame, expr, 0, &r);
  if (rc != 0) {
    *out = r;
    return -1;
  }
  if (r.ok && (!r.type || strcmp(r.type, "Bool") != 0)) {
    dbg_eval_result_free(&r);
    eval_fail(out, "condition must be a Bool expression");
    return -1;
  }
  *out = r;
  return 0;
}
