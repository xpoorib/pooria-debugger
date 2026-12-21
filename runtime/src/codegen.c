#include "codegen.h"

/* ================= emission context =================================== */

typedef struct {
  int break_lbl, continue_lbl;
  int is_forin;      /* break must pop the iterator */
  int try_depth;     /* fe->try_depth when the loop was entered */
} LoopCtx;

typedef struct {
  IRBuf ir;
  int proto_idx;
  LoopCtx *loops;
  int n_loops, cap_loops;
  int try_depth;
} FuncEmit;

typedef struct {
  SemaEnv *env;
  Image *img;
  ModuleInfo *mod;
  Arena *a;
  FuncEmit *fe;
} Codegen;

static void emit_stmt(Codegen *cg, Node *n);
static void emit_block(Codegen *cg, Node *blk);

static void emit(Codegen *cg, int op, int a, int b, int c, int line) {
  ir_emit(&cg->fe->ir, op, a, b, c, line);
}
static int new_lbl(void) { return ir_new_label(); }
static void place(Codegen *cg, int lbl, int line) {
  ir_place_label(&cg->fe->ir, lbl, line);
}

/* ================= const pool ========================================= */

static int c_int(Image *im, int64_t v) {
  for (int i = 0; i < im->n_consts; i++)
    if (im->consts[i].kind == C_INT && im->consts[i].i == v) return i;
  im->consts = por_realloc(im->consts, sizeof(Const) * (size_t)(im->n_consts + 1));
  Const *c = &im->consts[im->n_consts];
  c->kind = C_INT;
  c->i = v;
  c->n = 0;
  c->s = NULL;
  c->slen = 0;
  return im->n_consts++;
}
static int c_num(Image *im, double v) {
  for (int i = 0; i < im->n_consts; i++)
    if (im->consts[i].kind == C_NUM && im->consts[i].n == v) return i;
  im->consts = por_realloc(im->consts, sizeof(Const) * (size_t)(im->n_consts + 1));
  Const *c = &im->consts[im->n_consts];
  c->kind = C_NUM;
  c->n = v;
  c->i = 0;
  c->s = NULL;
  c->slen = 0;
  return im->n_consts++;
}
static int c_str(Image *im, const char *s, int len) {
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

static int proto_add(Image *im, const char *name, int arity) {
  if (im->n_protos == im->cap_protos) {
    /* grow by doubling, and zero the fresh slots: the capacity is kept
     * across calls so reserved headroom (debugger evaluations) is never
     * reallocated away */
    int cap = im->cap_protos ? im->cap_protos * 2 : 8;
    im->protos = por_realloc(im->protos, sizeof(Proto) * (size_t)cap);
    for (int i = im->cap_protos; i < cap; i++) memset(&im->protos[i], 0, sizeof(Proto));
    im->cap_protos = cap;
  }
  Proto *p = &im->protos[im->n_protos];
  memset(p, 0, sizeof *p);
  p->name = ({ int _k = c_str(im, name, (int)strlen(name)); im->consts[_k].s; });
  p->arity = arity;
  return im->n_protos++;
}

/* ================= loops & helpers ==================================== */

static void push_loop(Codegen *cg, int break_lbl, int cont_lbl, int is_forin) {
  FuncEmit *fe = cg->fe;
  if (fe->n_loops == fe->cap_loops) {
    fe->cap_loops = fe->cap_loops ? fe->cap_loops * 2 : 8;
    fe->loops = por_realloc(fe->loops, sizeof(LoopCtx) * (size_t)fe->cap_loops);
  }
  LoopCtx *l = &fe->loops[fe->n_loops++];
  l->break_lbl = break_lbl;
  l->continue_lbl = cont_lbl;
  l->is_forin = is_forin;
  l->try_depth = fe->try_depth;
}

static void emit_store_var(Codegen *cg, int slot, int captured, int line) {
  if (captured) emit(cg, OP_BOX, 0, 0, 0, line);
  emit(cg, OP_STORE_LOCAL, slot, 0, 0, line);
}

/* ================= expressions ========================================= */

static void emit_expr(Codegen *cg, Node *e);

/* Emit only the proto for a function node (N_FUNCDECL / N_FUNCEXPR) into
 * the image; returns the proto index (or -1 on failure). Used by
 * emit_closure (which then emits MAKE_CLOSURE / OP_IR_CAP) and by the
 * debugger evaluator, which compiles a synthetic function without a parent
 * function to create a closure from. Requires sema annotations on `n`. */
int cg_emit_function_proto(Codegen *cg, Node *n) {
  Image *img = cg->img;
  char buf[96];
  const char *name = n->name ? n->name : "<anon>";
  snprintf(buf, sizeof buf, "%s:%d", name, n->line);
  FuncEmit fe;
  memset(&fe, 0, sizeof fe);
  ir_init(&fe.ir);
  fe.proto_idx = proto_add(img, n->name ? n->name : buf, n->n_items);
  n->proto_idx = fe.proto_idx; /* debugger: AST node -> proto mapping */
  FuncEmit *enclosing = cg->fe;
  cg->fe = &fe;

  FuncInfo *fi = n->fi;
  int arity = fi ? fi->nparams : n->n_items;

  /* box captured parameters on entry */
  if (fi && fi->param_captured) {
    for (int i = 0; i < arity; i++)
      if (fi->param_captured[i]) {
        emit(cg, OP_LOAD_LOCAL, i, 0, 0, n->line);
        emit(cg, OP_BOX, 0, 0, 0, n->line);
        emit(cg, OP_STORE_LOCAL, i, 0, 0, n->line);
      }
  }

  Node *body = n->a;
  if (body)
    for (int i = 0; i < body->n_items; i++) emit_stmt(cg, body->items[i]);
  /* the implicit epilogue belongs to the last body line (not to the
   * declaration line) so stepping never reports a phantom line hit */
  int eline = fe.ir.n > 0 ? fe.ir.inst[fe.ir.n - 1].line : n->line;
  emit(cg, OP_PUSH_NIL, 0, 0, 0, eline);
  emit(cg, OP_RET, 0, 0, 0, eline);

  char *err = NULL;
  uint8_t *code = NULL;
  int len = 0;
  uint32_t *lo = NULL, *lv = NULL;
  int nl = 0;
  if (ir_lower(&fe.ir, &code, &len, &lo, &lv, &nl, &err) != 0) {
    diags_add(cg->env->errs, n->file, n->line, n->col, "%s", err ? err : "lower failed");
    free(err);
    code = NULL;
    len = 0;
    nl = 0;
  }
  Proto *p = &img->protos[fe.proto_idx];
  p->code = code;
  p->code_len = len;
  p->line_off = lo;
  p->line_val = lv;
  p->nlines = nl;
  p->max_locals = fi ? fi->n_slots : arity;
  p->arity = arity;
  p->n_upvals = fi ? fi->n_caps : 0;
  p->nparams = arity;
  if (arity > 0) {
    p->param_names = por_calloc((size_t)arity, sizeof(char *));
    for (int i = 0; i < arity; i++) {
      int kp = c_str(img, n->items[i]->name, (int)strlen(n->items[i]->name));
      p->param_names[i] = img->consts[kp].s;
    }
  }
  ir_free(&fe.ir);
  free(fe.loops);
  cg->fe = enclosing;
  return fe.proto_idx;
}

/* Emit the synthetic debugger evaluation function (see sema_eval_snippet)
 * into the image. Returns the proto index of the evaluation function or -1
 * on failure (diagnostics in env->errs). The function captures no upvalues:
 * its only inputs are its typed parameters. */
int cg_emit_eval_proto(SemaEnv *env, Node *fn, ModuleInfo *mod, Image *img) {
  Codegen cg;
  memset(&cg, 0, sizeof cg);
  cg.env = env;
  cg.img = img;
  cg.mod = mod;
  cg.a = env->a;
  cg.fe = NULL;
  return cg_emit_function_proto(&cg, fn);
}

static void emit_closure(Codegen *cg, Node *n) {
  /* Build the nested proto in its own emission context, then emit
   * MAKE_CLOSURE in the enclosing IR (the captures refer to the enclosing
   * frame, so they are emitted here, not in the nested proto). */
  FuncEmit *enclosing = cg->fe;
  (void)cg_emit_function_proto(cg, n);
  cg->fe = enclosing;
  FuncInfo *fi = n->fi;
  int n_caps = fi ? fi->n_caps : 0;
  emit(cg, OP_MAKE_CLOSURE, n->proto_idx, n_caps, 0, n->line);
  if (fi)
    for (int i = 0; i < fi->n_caps; i++)
      emit(cg, OP_IR_CAP, fi->caps[i].is_upval, fi->caps[i].index, 0, n->line);
}

static void emit_ident_value(Codegen *cg, Node *e) {
  switch (e->res) {
    case RES_LOCAL:
      emit(cg, e->is_cell ? OP_LOAD_CELL : OP_LOAD_LOCAL, e->slot, 0, 0, e->line);
      break;
    case RES_UPVAL:
      emit(cg, OP_LOAD_UPVAL, e->slot, 0, 0, e->line);
      break;
    case RES_GLOBAL:
      emit(cg, OP_LOAD_GLOBAL, e->slot, 0, 0, e->line);
      break;
    default:
      diags_add(cg->env->errs, e->file, e->line, e->col,
                "internal: unresolved identifier '%s'", e->name);
  }
}

static void emit_expr(Codegen *cg, Node *e) {
  Image *im = cg->img;
  switch (e->kind) {
    case N_INT:
      emit(cg, OP_PUSH_INT, c_int(im, e->i), 0, 0, e->line);
      break;
    case N_FLOAT:
      emit(cg, OP_PUSH_FLOAT, c_num(im, e->n), 0, 0, e->line);
      break;
    case N_STR:
      emit(cg, OP_PUSH_STR, c_str(im, e->s, (int)strlen(e->s)), 0, 0, e->line);
      break;
    case N_BOOL:
      emit(cg, e->i ? OP_PUSH_TRUE : OP_PUSH_FALSE, 0, 0, 0, e->line);
      break;
    case N_NIL:
      emit(cg, OP_PUSH_NIL, 0, 0, 0, e->line);
      break;
    case N_IDENT:
      emit_ident_value(cg, e);
      break;
    case N_UNARY:
      emit_expr(cg, e->a);
      emit(cg, e->op == TK_NOT ? OP_NOT : OP_NEG, 0, 0, 0, e->line);
      break;
    case N_BINARY: {
      if (e->op == TK_AND || e->op == TK_OR) {
        int lend = new_lbl();
        emit_expr(cg, e->a);
        emit(cg, OP_DUP, 0, 0, 0, e->line);
        emit(cg, e->op == TK_AND ? OP_JMP_IF_FALSE : OP_JMP_IF_TRUE, lend, 0, 0, e->line);
        emit(cg, OP_POP, 0, 0, 0, e->line);
        emit_expr(cg, e->b);
        place(cg, lend, e->line);
        break;
      }
      emit_expr(cg, e->a);
      emit_expr(cg, e->b);
      int op = OP_ADD;
      switch (e->op) {
        case TK_PLUS: op = OP_ADD; break;
        case TK_MINUS: op = OP_SUB; break;
        case TK_STAR: op = OP_MUL; break;
        case TK_SLASH: op = OP_DIV; break;
        case TK_PERCENT: op = OP_MOD; break;
        case TK_EQEQ: op = OP_EQ; break;
        case TK_BANG_EQ: op = OP_NE; break;
        case TK_LT: op = OP_LT; break;
        case TK_LE: op = OP_LE; break;
        case TK_GT: op = OP_GT; break;
        case TK_GE: op = OP_GE; break;
      }
      emit(cg, op, 0, 0, 0, e->line);
      /* spec 5.3: arithmetic through Any is statically Num; materialize
       * so an all-Int runtime pair yields a Num value */
      if (e->type && e->type->kind == TY_NUM &&
          (e->a->type->kind == TY_ANY || e->b->type->kind == TY_ANY))
        emit(cg, OP_TONUM, 0, 0, 0, e->line);
      break;
    }
    case N_WIDEN:
      emit_expr(cg, e->a);
      emit(cg, OP_TONUM, 0, 0, 0, e->line);
      break;
    case N_CALL:
      emit_expr(cg, e->a);
      for (int i = 0; i < e->n_items; i++) emit_expr(cg, e->items[i]);
      emit(cg, OP_CALL, e->n_items, 0, 0, e->line);
      break;
    case N_INDEX:
      emit_expr(cg, e->a);
      emit_expr(cg, e->b);
      emit(cg, OP_INDEX_GET, 0, 0, 0, e->line);
      break;
    case N_MEMBER:
      emit_expr(cg, e->a);
      emit(cg, OP_FIELD_GET, c_str(im, e->name, (int)strlen(e->name)), 0, 0, e->line);
      break;
    case N_LISTLIT:
      for (int i = 0; i < e->n_items; i++) emit_expr(cg, e->items[i]);
      emit(cg, OP_NEW_LIST, e->n_items, 0, 0, e->line);
      break;
    case N_MAPLIT:
      for (int i = 0; i < e->n_items; i++) {
        emit_expr(cg, e->items[i]);
        emit_expr(cg, e->items2[i]);
      }
      emit(cg, OP_NEW_MAP, e->n_items, 0, 0, e->line);
      break;
    case N_RECLIT: {
      RecordDef *rec = e->rec;
      /* fields are evaluated in declaration order (documented) */
      for (int j = 0; j < rec->nfields; j++)
        for (int i = 0; i < e->n_items; i++)
          if (e->ord && e->ord[i] == j) emit_expr(cg, e->items[i]);
      emit(cg, OP_NEW_RECORD, rec->global_idx, 0, 0, e->line);
      break;
    }
    case N_FUNCEXPR:
      emit_closure(cg, e);
      break;
    default:
      diags_add(cg->env->errs, e->file, e->line, e->col,
                "internal: cannot emit expression %s", node_kind_name(e->kind));
  }
}

/* ================= statements ========================================== */

static void emit_block(Codegen *cg, Node *blk) {
  for (int i = 0; i < blk->n_items; i++) emit_stmt(cg, blk->items[i]);
}

static void emit_stmt(Codegen *cg, Node *n) {
  Image *im = cg->img;
  switch (n->kind) {
    case N_LET: case N_FIX:
      emit_expr(cg, n->a);
      if (n->res == RES_GLOBAL)
        emit(cg, OP_STORE_GLOBAL, n->slot, 0, 0, n->line);
      else
        emit_store_var(cg, n->slot, n->captured, n->line);
      break;
    case N_SET: {
      Node *lv = n->a;
      if (lv->kind == N_IDENT) {
        emit_expr(cg, n->b);
        if (lv->res == RES_GLOBAL)
          emit(cg, OP_STORE_GLOBAL, lv->slot, 0, 0, n->line);
        else if (lv->res == RES_UPVAL)
          emit(cg, OP_STORE_UPVAL, lv->slot, 0, 0, n->line);
        else if (lv->is_cell)
          emit(cg, OP_STORE_CELL, lv->slot, 0, 0, n->line);
        else
          emit(cg, OP_STORE_LOCAL, lv->slot, 0, 0, n->line);
      } else if (lv->kind == N_INDEX) {
        emit_expr(cg, lv->a);
        emit_expr(cg, lv->b);
        emit_expr(cg, n->b);
        emit(cg, OP_INDEX_SET, 0, 0, 0, n->line);
      } else { /* member */
        emit_expr(cg, lv->a);
        emit_expr(cg, n->b);
        emit(cg, OP_FIELD_SET, c_str(im, lv->name, (int)strlen(lv->name)), 0, 0, n->line);
      }
      break;
    }
    case N_EXPRSTMT:
      if (n->flag == 2) {
        /* debugger evaluation: the value of the last expression statement
         * is the result of the synthetic evaluation function */
        emit_expr(cg, n->a);
        emit(cg, OP_RET, 0, 0, 0, n->line);
        break;
      }
      if (n->flag) {
        /* REPL: print the value of the last expression */
        emit(cg, OP_LOAD_GLOBAL, 0 /* prelude print */, 0, 0, n->line);
        emit_expr(cg, n->a);
        emit(cg, OP_CALL, 1, 0, 0, n->line);
        emit(cg, OP_POP, 0, 0, 0, n->line);
      } else {
        emit_expr(cg, n->a);
        emit(cg, OP_POP, 0, 0, 0, n->line);
      }
      break;
    case N_IF: {
      int lelse = new_lbl(), lend = new_lbl();
      emit_expr(cg, n->a);
      emit(cg, OP_JMP_IF_FALSE, lelse, 0, 0, n->line);
      emit_block(cg, n->b);
      emit(cg, OP_JMP, lend, 0, 0, n->line);
      place(cg, lelse, n->line);
      if (n->c) {
        if (n->c->kind == N_IF) emit_stmt(cg, n->c);
        else emit_block(cg, n->c);
      }
      place(cg, lend, n->line);
      break;
    }
    case N_WHILE: {
      int lcheck = new_lbl(), lend = new_lbl();
      place(cg, lcheck, n->line);
      emit_expr(cg, n->a);
      emit(cg, OP_JMP_IF_FALSE, lend, 0, 0, n->line);
      push_loop(cg, lend, lcheck, 0);
      emit_block(cg, n->b);
      cg->fe->n_loops--;
      emit(cg, OP_JMP, lcheck, 0, 0, n->line);
      place(cg, lend, n->line);
      break;
    }
    case N_FORIN: {
      int lcont = new_lbl(), lend = new_lbl();
      emit_expr(cg, n->a);
      emit(cg, OP_ITER_NEW, 0, 0, 0, n->line);
      place(cg, lcont, n->line);
      emit(cg, OP_ITER_NEXT, lend, 0, 0, n->line);
      emit_store_var(cg, n->slot, n->captured, n->line);
      push_loop(cg, lend, lcont, 1);
      emit_block(cg, n->b);
      cg->fe->n_loops--;
      emit(cg, OP_JMP, lcont, 0, 0, n->line);
      place(cg, lend, n->line);
      break;
    }
    case N_FORRANGE: {
      int lcheck = new_lbl(), lbody = new_lbl(), lcont = new_lbl(),
          lend = new_lbl(), lpos = new_lbl(), lok = new_lbl();
      int var = (int)n->slot, to = (int)n->i, step = n->flag;
      emit_expr(cg, n->a);              /* from */
      emit_store_var(cg, var, n->captured, n->line);
      emit_expr(cg, n->b);              /* to */
      emit(cg, OP_STORE_LOCAL, to, 0, 0, n->line);
      if (n->c) emit_expr(cg, n->c);
      else emit(cg, OP_PUSH_INT, c_int(im, 1), 0, 0, n->line);
      emit(cg, OP_STORE_LOCAL, step, 0, 0, n->line);
      /* step == 0 guard */
      emit(cg, OP_LOAD_LOCAL, step, 0, 0, n->line);
      emit(cg, OP_PUSH_INT, c_int(im, 0), 0, 0, n->line);
      emit(cg, OP_EQ, 0, 0, 0, n->line);
      emit(cg, OP_JMP_IF_FALSE, lok, 0, 0, n->line);
      emit(cg, OP_PUSH_STR, c_str(im, "loop step cannot be zero", 24), 0, 0, n->line);
      emit(cg, OP_RAISE, 0, 0, 0, n->line);
      place(cg, lok, n->line);
      place(cg, lcheck, n->line);
      /* choose comparison direction from the sign of the step */
      emit(cg, OP_LOAD_LOCAL, step, 0, 0, n->line);
      emit(cg, OP_PUSH_INT, c_int(im, 0), 0, 0, n->line);
      emit(cg, OP_GT, 0, 0, 0, n->line);
      emit(cg, OP_JMP_IF_TRUE, lpos, 0, 0, n->line);
      emit(cg, OP_LOAD_LOCAL, var, 0, 0, n->line);
      emit(cg, OP_LOAD_LOCAL, to, 0, 0, n->line);
      emit(cg, OP_GE, 0, 0, 0, n->line);
      emit(cg, OP_JMP_IF_TRUE, lbody, 0, 0, n->line);
      emit(cg, OP_JMP, lend, 0, 0, n->line);
      place(cg, lpos, n->line);
      emit(cg, OP_LOAD_LOCAL, var, 0, 0, n->line);
      emit(cg, OP_LOAD_LOCAL, to, 0, 0, n->line);
      emit(cg, OP_LE, 0, 0, 0, n->line);
      emit(cg, OP_JMP_IF_TRUE, lbody, 0, 0, n->line);
      emit(cg, OP_JMP, lend, 0, 0, n->line);
      place(cg, lbody, n->line);
      push_loop(cg, lend, lcont, 0);
      emit_block(cg, n->d);
      cg->fe->n_loops--;
      place(cg, lcont, n->line);
      emit(cg, OP_LOAD_LOCAL, var, 0, 0, n->line);
      emit(cg, OP_LOAD_LOCAL, step, 0, 0, n->line);
      emit(cg, OP_ADD, 0, 0, 0, n->line);
      emit_store_var(cg, var, n->captured, n->line);
      emit(cg, OP_JMP, lcheck, 0, 0, n->line);
      place(cg, lend, n->line);
      break;
    }
    case N_RETURN:
      if (n->a) emit_expr(cg, n->a);
      else emit(cg, OP_PUSH_NIL, 0, 0, 0, n->line);
      emit(cg, OP_RET, 0, 0, 0, n->line);
      break;
    case N_BREAK: case N_CONTINUE: {
      LoopCtx *l = cg->fe->n_loops ? &cg->fe->loops[cg->fe->n_loops - 1] : NULL;
      if (!l) {
        diags_add(cg->env->errs, n->file, n->line, n->col,
                  "internal: %s outside loop at codegen",
                  n->kind == N_BREAK ? "break" : "continue");
        break;
      }
      /* discard active attempt handlers crossed by the jump */
      for (int i = l->try_depth; i < cg->fe->try_depth; i++)
        emit(cg, OP_POP_TRY, 0, 0, 0, n->line);
      if (n->kind == N_BREAK && l->is_forin)
        emit(cg, OP_POP, 0, 0, 0, n->line); /* drop the iterator */
      emit(cg, OP_JMP, n->kind == N_BREAK ? l->break_lbl : l->continue_lbl,
           0, 0, n->line);
      break;
    }
    case N_RAISE:
      emit_expr(cg, n->a);
      emit(cg, OP_RAISE, 0, 0, 0, n->line);
      break;
    case N_ATTEMPT: {
      int lhandler = new_lbl(), lend = new_lbl();
      emit(cg, OP_PUSH_TRY, lhandler, 0, 0, n->line);
      cg->fe->try_depth++;
      emit_block(cg, n->a);
      cg->fe->try_depth--;
      emit(cg, OP_POP_TRY, 0, 0, 0, n->line);
      emit(cg, OP_JMP, lend, 0, 0, n->line);
      place(cg, lhandler, n->line);
      /* handler entry: error value on stack */
      if (n->name)
        emit_store_var(cg, n->slot, n->captured, n->line);
      else
        emit(cg, OP_POP, 0, 0, 0, n->line);
      emit_block(cg, n->d);
      place(cg, lend, n->line);
      break;
    }
    case N_FUNCDECL:
      emit_closure(cg, n);
      if (n->res == RES_GLOBAL)
        emit(cg, OP_STORE_GLOBAL, n->slot, 0, 0, n->line);
      else
        emit_store_var(cg, n->slot, n->captured, n->line);
      break;
    case N_USE:
      emit(cg, OP_PUSH_MODULE, n->mod ? n->mod->module_idx : 0, 0, 0, n->line);
      emit(cg, OP_STORE_GLOBAL, n->slot, 0, 0, n->line);
      break;
    case N_NATIVEDECL:
      emit(cg, OP_PUSH_NATIVE, c_str(im, n->name, (int)strlen(n->name)), 0, 0, n->line);
      emit(cg, OP_STORE_GLOBAL, n->slot, 0, 0, n->line);
      break;
    case N_TYPEDECL:
      break; /* types are static */
    case N_BLOCK:
      emit_block(cg, n);
      break;
    default:
      diags_add(cg->env->errs, n->file, n->line, n->col,
                "internal: cannot emit statement %s", node_kind_name(n->kind));
  }
}

/* ================= module entry ======================================== */

int codegen_module(SemaEnv *env, Node *program, ModuleInfo *mod, Image *img) {
  Codegen cg;
  memset(&cg, 0, sizeof cg);
  cg.env = env;
  cg.img = img;
  cg.mod = mod;
  cg.a = env->a;

  FuncEmit fe;
  memset(&fe, 0, sizeof fe);
  ir_init(&fe.ir);
  fe.proto_idx = proto_add(img, mod->name, 0);
  program->proto_idx = fe.proto_idx; /* debugger: module init proto */
  cg.fe = &fe;

  int line0 = program->line;
  for (int i = 0; i < program->n_items; i++) emit_stmt(&cg, program->items[i]);
  if (fe.ir.n > 0) line0 = fe.ir.inst[fe.ir.n - 1].line; /* epilogue line */
  emit(&cg, OP_PUSH_NIL, 0, 0, 0, line0);
  emit(&cg, OP_RET, 0, 0, 0, line0);

  char *err = NULL;
  uint8_t *code = NULL;
  int len = 0;
  uint32_t *lo = NULL, *lv = NULL;
  int nl = 0;
  if (ir_lower(&fe.ir, &code, &len, &lo, &lv, &nl, &err) != 0) {
    diags_add(env->errs, program->file, 1, 1, "%s", err ? err : "lower failed");
    free(err);
    ir_free(&fe.ir);
    free(fe.loops);
    return -1;
  }
  Proto *mp = &img->protos[fe.proto_idx];
  mp->code = code;
  mp->code_len = len;
  mp->line_off = lo;
  mp->line_val = lv;
  mp->nlines = nl;
  mp->max_locals = program->slot; /* module-init frame slots */
  mp->arity = 0;
  mp->n_upvals = 0;
  ir_free(&fe.ir);
  free(fe.loops);
  return env->errs->len ? -1 : 0;
}
