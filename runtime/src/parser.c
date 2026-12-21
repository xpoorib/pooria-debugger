#include "parser.h"

/* ---- helpers ---------------------------------------------------------- */

static void advance(Parser *p) {
  if (p->cur.kind == TK_STRING || p->cur.kind == TK_IDENT || p->cur.kind == TK_ERROR)
    token_free(&p->cur);
  p->cur = lexer_next(&p->lx);
}

static void perr(Parser *p, const char *fmt, ...) {
  if (p->panic) return;
  p->panic = 1;
  p->at_eof = (p->cur.kind == TK_EOF);
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)n + 1);
  vsnprintf(msg, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  diags_add(p->errs, p->cur.file ? p->cur.file : p->src->name,
            p->cur.line, p->cur.col, "%s", msg);
  free(msg);
}

static int check(Parser *p, TokenKind k) { return p->cur.kind == k; }

static int accept(Parser *p, TokenKind k) {
  if (p->cur.kind == k) { advance(p); return 1; }
  return 0;
}

static int expect(Parser *p, TokenKind k, const char *what) {
  if (p->cur.kind == k) { advance(p); return 1; }
  perr(p, "expected %s, found %s", what, token_kind_name(p->cur.kind));
  return 0;
}

/* Copy the current token's string into the arena and consume it. */
static char *take_name(Parser *p) {
  if (p->cur.kind != TK_IDENT) {
    perr(p, "expected an identifier, found %s", token_kind_name(p->cur.kind));
    return NULL;
  }
  char *s = arena_strdup(p->a, p->cur.s);
  advance(p);
  return s;
}

static Node *nn(Parser *p, NodeKind k) {
  return node_new(p->a, k, p->cur.line, p->cur.col, p->src->name);
}

/* Grow an AST list inside the arena (lists live as long as the AST). */
static void *agrow(Arena *a, void *arr, int n, size_t elem) {
  void *q = arena_alloc(a, elem * (size_t)(n + 1));
  if (arr && n > 0) memcpy(q, arr, elem * (size_t)n);
  return q;
}

static void list_push(Parser *p, Node ***arr, int *n, Node *item) {
  *arr = agrow(p->a, *arr, *n, sizeof(Node *));
  (*arr)[(*n)++] = item;
}

/* ---- types ------------------------------------------------------------ */

/* Type-parameter lists on declarations: `type Box[T] { ... }`,
 * `function id[T](...)`. Names may not shadow built-ins and may not
 * repeat. Generic parameters are accepted only on named declarations;
 * anonymous functions inherit the enclosing declaration's parameters. */
static int tparam_name_ok(const char *nm) {
  static const char *reserved[] = {"Int", "Num", "Bool", "Text", "Void",
                                   "Nil", "Any", "Func", "Error", "List",
                                   "Map", NULL};
  for (int i = 0; reserved[i]; i++)
    if (strcmp(nm, reserved[i]) == 0) return 0;
  return 1;
}

static int parse_tparams(Parser *p, char ***out, int *n) {
  *out = NULL;
  *n = 0;
  if (!accept(p, TK_LBRACKET)) return 1;
  char **tmp = NULL;
  int cnt = 0;
  do {
    if (p->cur.kind != TK_IDENT) {
      perr(p, "expected a type parameter name, found %s",
           token_kind_name(p->cur.kind));
      free(tmp);
      return 0;
    }
    char *nm = take_name(p);
    if (!nm) { free(tmp); return 0; }
    if (!tparam_name_ok(nm)) {
      perr(p, "type parameter '%s' shadows a built-in type name", nm);
      free(tmp);
      return 0;
    }
    for (int i = 0; i < cnt; i++)
      if (strcmp(tmp[i], nm) == 0) {
        perr(p, "duplicate type parameter '%s'", nm);
        free(tmp);
        return 0;
      }
    tmp = por_realloc(tmp, sizeof(char *) * (size_t)(cnt + 1));
    tmp[cnt++] = nm;
  } while (accept(p, TK_COMMA));
  if (!expect(p, TK_RBRACKET, "']' after type parameters")) {
    free(tmp);
    return 0;
  }
  char **arr = arena_alloc(p->a, sizeof(char *) * (size_t)cnt);
  for (int i = 0; i < cnt; i++) arr[i] = arena_strdup(p->a, tmp[i]);
  free(tmp);
  *out = arr;
  *n = cnt;
  return 1;
}

static Type *parse_type(Parser *p) {
  if (p->cur.kind != TK_IDENT) {
    perr(p, "expected a type name, found %s", token_kind_name(p->cur.kind));
    return NULL;
  }
  char *name = take_name(p);
  if (!name) return NULL;
  Type *t = type_named(p->a, name);
  if (accept(p, TK_LBRACKET)) {
    /* generic arguments: List[T], Map[K, V] */
    Vec args; vec_init(&args);
    do {
      Type *arg = parse_type(p);
      if (!arg) { vec_free(&args); return NULL; }
      vec_push(&args, arg);
    } while (accept(p, TK_COMMA));
    if (!expect(p, TK_RBRACKET, "']'")) { vec_free(&args); return NULL; }
    if (strcmp(name, "List") == 0 && args.len == 1) {
      t = type_list(p->a, args.items[0]);
    } else if (strcmp(name, "Map") == 0 && args.len == 2) {
      t = type_map(p->a, args.items[0], args.items[1]);
    } else {
      /* user generic type (Box[Int]): keep the name plus raw arguments;
       * sema resolves the name and checks arity against the
       * declaration's parameter list */
      t->targs = arena_alloc(p->a,
                             sizeof(Type *) * (size_t)(args.len ? args.len : 1));
      for (int i = 0; i < args.len; i++) t->targs[i] = args.items[i];
      t->ntargs = args.len;
    }
    vec_free(&args);
  }
  return t;
}

/* ---- parameters ------------------------------------------------------- */

static Node **parse_params(Parser *p, int *out_n) {
  *out_n = 0;
  Node **params = NULL;
  if (!expect(p, TK_LPAREN, "'('")) return NULL;
  if (!check(p, TK_RPAREN)) {
    do {
      Node *param = nn(p, N_PARAM);
      param->name = take_name(p);
      if (!param->name) return NULL;
      if (!expect(p, TK_AS, "'as' after parameter name")) return NULL;
      param->type = parse_type(p);
      if (!param->type) return NULL;
      list_push(p, &params, out_n, param);
    } while (accept(p, TK_COMMA));
  }
  if (!expect(p, TK_RPAREN, "')'")) return NULL;
  return params;
}

/* ---- expressions ------------------------------------------------------ */

static Node *parse_expr(Parser *p);
static Node *parse_unary(Parser *p);
static Node *parse_stmt_in_block(Parser *p);

static Node *parse_primary(Parser *p) {
  Token t = p->cur;
  switch (t.kind) {
    case TK_INT: {
      Node *n = nn(p, N_INT);
      n->i = t.i;
      advance(p);
      return n;
    }
    case TK_FLOAT: {
      Node *n = nn(p, N_FLOAT);
      n->n = t.n;
      advance(p);
      return n;
    }
    case TK_STRING: {
      Node *n = nn(p, N_STR);
      n->s = arena_strdup(p->a, t.s);
      advance(p);
      return n;
    }
    case TK_TRUE: { Node *n = nn(p, N_BOOL); n->i = 1; advance(p); return n; }
    case TK_FALSE: { Node *n = nn(p, N_BOOL); n->i = 0; advance(p); return n; }
    case TK_NIL: { Node *n = nn(p, N_NIL); advance(p); return n; }
    case TK_IDENT: {
      char *name = take_name(p);
      if (!name) return NULL;
      if (check(p, TK_LBRACE)) {
        /* record literal: Name { field: expr, ... } */
        Node *n = nn(p, N_RECLIT);
        n->name = name;
        advance(p); /* { */
        if (!check(p, TK_RBRACE)) {
          do {
            char *fname = take_name(p);
            if (!fname) return NULL;
            if (!expect(p, TK_COLON, "':' after record field name")) return NULL;
            Node *v = parse_expr(p);
            if (!v) return NULL;
            n->names = agrow(p->a, n->names, n->n_names, sizeof(char *));
            n->names[n->n_names++] = fname;
            list_push(p, &n->items, &n->n_items, v);
          } while (accept(p, TK_COMMA));
        }
        if (!expect(p, TK_RBRACE, "'}'")) return NULL;
        return n;
      }
      Node *n = nn(p, N_IDENT);
      n->name = name;
      return n;
    }
    case TK_LPAREN: {
      advance(p);
      Node *e = parse_expr(p);
      if (!e) return NULL;
      if (!expect(p, TK_RPAREN, "')'")) return NULL;
      return e;
    }
    case TK_LBRACKET: {
      Node *n = nn(p, N_LISTLIT);
      advance(p);
      if (!check(p, TK_RBRACKET)) {
        do {
          Node *e = parse_expr(p);
          if (!e) return NULL;
          list_push(p, &n->items, &n->n_items, e);
        } while (accept(p, TK_COMMA));
      }
      if (!expect(p, TK_RBRACKET, "']'")) return NULL;
      return n;
    }
    case TK_LBRACE: {
      /* map literal { key: value, ... } */
      Node *n = nn(p, N_MAPLIT);
      advance(p);
      if (!check(p, TK_RBRACE)) {
        do {
          Node *k = parse_expr(p);
          if (!k) return NULL;
          if (!expect(p, TK_COLON, "':' between map key and value")) return NULL;
          Node *v = parse_expr(p);
          if (!v) return NULL;
          list_push(p, &n->items, &n->n_items, k);
          list_push(p, &n->items2, &n->n_items2, v);
        } while (accept(p, TK_COMMA));
      }
      if (!expect(p, TK_RBRACE, "'}'")) return NULL;
      return n;
    }
    case TK_FUNCTION: {
      Node *n = nn(p, N_FUNCEXPR);
      advance(p);
      n->items = parse_params(p, &n->n_items);
      if (!n->items && n->n_items != 0) return NULL;
      if (accept(p, TK_AS)) {
        n->ret = parse_type(p);
        if (!n->ret) return NULL;
      }
      /* body: statements until 'end' */
      Node *body = nn(p, N_BLOCK);
      while (!check(p, TK_END) && !check(p, TK_EOF) && !p->panic) {
        Node *s = parse_stmt_in_block(p);
        if (!s) return NULL;
        list_push(p, &body->items, &body->n_items, s);
      }
      n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close function")) return NULL;
      n->a = body;
      return n;
    }
    default:
      perr(p, "expected an expression, found %s", token_kind_name(p->cur.kind));
      return NULL;
  }
}

static Node *parse_postfix(Parser *p) {
  Node *e = parse_primary(p);
  if (!e) return NULL;
  for (;;) {
    if (check(p, TK_LPAREN)) {
      Node *call = nn(p, N_CALL);
      call->line = e->line;
      call->col = e->col;
      advance(p);
      if (!check(p, TK_RPAREN)) {
        do {
          Node *arg = parse_expr(p);
          if (!arg) return NULL;
          list_push(p, &call->items, &call->n_items, arg);
        } while (accept(p, TK_COMMA));
      }
      if (!expect(p, TK_RPAREN, "')' after arguments")) return NULL;
      call->a = e;
      e = call;
    } else if (check(p, TK_LBRACKET)) {
      Node *ix = nn(p, N_INDEX);
      ix->line = e->line;
      ix->col = e->col;
      advance(p);
      ix->a = e;
      ix->b = parse_expr(p);
      if (!ix->b) return NULL;
      if (!expect(p, TK_RBRACKET, "']'")) return NULL;
      e = ix;
    } else if (check(p, TK_DOT)) {
      advance(p); /* . */
      Node *m = nn(p, N_MEMBER);
      m->line = e->line;
      m->col = e->col;
      m->name = take_name(p);
      if (!m->name) return NULL;
      m->a = e;
      e = m;
    } else break;
  }
  return e;
}

/* Nesting limits: recursive descent burns ~7 C frames per expression level
 * and ~10 per block level. Measured (ASan): expressions crash at ~20000
 * levels, blocks past ~10000 — reject well before that with a diagnostic. */
#define POR_MAX_EXPR_DEPTH 12000
#define POR_MAX_BLOCK_DEPTH 10000

static Node *parse_unary_inner(Parser *p) {
  if (check(p, TK_MINUS)) {
    Node *n = nn(p, N_UNARY);
    n->op = TK_MINUS;
    advance(p);
    n->a = parse_unary(p);
    return n->a ? n : NULL;
  }
  return parse_postfix(p);
}

static Node *parse_unary(Parser *p) {
  if (++p->expr_depth > POR_MAX_EXPR_DEPTH) {
    perr(p, "expression too deeply nested (limit %d)", POR_MAX_EXPR_DEPTH);
    p->panic = 1;
    p->expr_depth--;
    return NULL;
  }
  Node *e = parse_unary_inner(p);
  p->expr_depth--;
  return e;
}

static Node *parse_mul(Parser *p) {
  Node *e = parse_unary(p);
  if (!e) return NULL;
  while (check(p, TK_STAR) || check(p, TK_SLASH) || check(p, TK_PERCENT)) {
    int op = p->cur.kind;
    advance(p);
    Node *n = nn(p, N_BINARY);
    n->op = op;
    n->a = e;
    n->b = parse_unary(p);
    if (!n->b) return NULL;
    e = n;
  }
  return e;
}

static Node *parse_add(Parser *p) {
  Node *e = parse_mul(p);
  if (!e) return NULL;
  while (check(p, TK_PLUS) || check(p, TK_MINUS)) {
    int op = p->cur.kind;
    advance(p);
    Node *n = nn(p, N_BINARY);
    n->op = op;
    n->a = e;
    n->b = parse_mul(p);
    if (!n->b) return NULL;
    e = n;
  }
  return e;
}

static Node *parse_cmp(Parser *p) {
  Node *e = parse_add(p);
  if (!e) return NULL;
  while (check(p, TK_EQEQ) || check(p, TK_BANG_EQ) || check(p, TK_LT) ||
         check(p, TK_LE) || check(p, TK_GT) || check(p, TK_GE)) {
    int op = p->cur.kind;
    advance(p);
    Node *n = nn(p, N_BINARY);
    n->op = op;
    n->a = e;
    n->b = parse_add(p);
    if (!n->b) return NULL;
    e = n;
  }
  return e;
}

static Node *parse_not(Parser *p) {
  if (check(p, TK_NOT)) {
    Node *n = nn(p, N_UNARY);
    n->op = TK_NOT;
    advance(p);
    n->a = parse_not(p);
    return n->a ? n : NULL;
  }
  return parse_cmp(p);
}

static Node *parse_and(Parser *p) {
  Node *e = parse_not(p);
  if (!e) return NULL;
  while (check(p, TK_AND)) {
    advance(p);
    Node *n = nn(p, N_BINARY);
    n->op = TK_AND;
    n->a = e;
    n->b = parse_not(p);
    if (!n->b) return NULL;
    e = n;
  }
  return e;
}

static Node *parse_expr(Parser *p) {
  Node *e = parse_and(p);
  if (!e) return NULL;
  while (check(p, TK_OR)) {
    advance(p);
    Node *n = nn(p, N_BINARY);
    n->op = TK_OR;
    n->a = e;
    n->b = parse_and(p);
    if (!n->b) return NULL;
    e = n;
  }
  return e;
}

/* ---- statements ------------------------------------------------------- */

static Node *parse_block_until(Parser *p, const TokenKind *terms, int nterms);
static Node *parse_block_until_inner(Parser *p, const TokenKind *terms, int nterms);

static int is_term(Parser *p, const TokenKind *terms, int nterms) {
  for (int i = 0; i < nterms; i++)
    if (p->cur.kind == terms[i]) return 1;
  return 0;
}

static Node *parse_lvalue(Parser *p) {
  Node *base = nn(p, N_IDENT);
  base->name = take_name(p);
  if (!base->name) return NULL;
  Node *e = base;
  for (;;) {
    if (check(p, TK_LBRACKET)) {
      Node *ix = nn(p, N_INDEX);
      ix->line = e->line;
      ix->col = e->col;
      advance(p);
      ix->a = e;
      ix->b = parse_expr(p);
      if (!ix->b) return NULL;
      if (!expect(p, TK_RBRACKET, "']'")) return NULL;
      e = ix;
    } else if (check(p, TK_DOT)) {
      advance(p);
      Node *m = nn(p, N_MEMBER);
      m->line = e->line;
      m->col = e->col;
      m->name = take_name(p);
      if (!m->name) return NULL;
      m->a = e;
      e = m;
    } else break;
  }
  return e;
}

/* Forward declaration used by function-expression bodies. */
Node *parse_stmt_in_block(Parser *p);

static Node *parse_stmt(Parser *p) {
  switch (p->cur.kind) {
    case TK_LET:
    case TK_FIX: {
      int is_fix = p->cur.kind == TK_FIX;
      Node *n = nn(p, is_fix ? N_FIX : N_LET);
      advance(p);
      n->name = take_name(p);
      if (!n->name) return NULL;
      if (accept(p, TK_AS)) {
        n->type = parse_type(p);
        if (!n->type) return NULL;
      }
      if (!expect(p, TK_BE, "'be' in declaration")) return NULL;
      n->a = parse_expr(p);
      if (!n->a) return NULL;
      if (!expect(p, TK_DOT_END, "'.' at end of declaration")) return NULL;
      return n;
    }
    case TK_SET: {
      Node *n = nn(p, N_SET);
      advance(p);
      n->a = parse_lvalue(p);
      if (!n->a) return NULL;
      if (!expect(p, TK_TO, "'to' in set statement")) return NULL;
      n->b = parse_expr(p);
      if (!n->b) return NULL;
      if (!expect(p, TK_DOT_END, "'.' at end of set statement")) return NULL;
      return n;
    }
    case TK_IF: {
      Node *n = nn(p, N_IF);
      advance(p);
      n->a = parse_expr(p);
      if (!n->a) return NULL;
      if (!expect(p, TK_THEN, "'then' after if condition")) return NULL;
      static const TokenKind thenterms[] = {TK_ELSE, TK_END, TK_EOF};
      n->b = parse_block_until(p, thenterms, 3);
      if (!n->b) return NULL;
      if (accept(p, TK_ELSE)) {
        if (check(p, TK_IF)) {
          /* `else if` chain: nested N_IF nodes that share ONE trailing
           * `end` (as in the spec's FizzBuzz example). */
          Node *cur = n;
          while (check(p, TK_IF)) {
            Node *inner = nn(p, N_IF);
            advance(p); /* if */
            inner->a = parse_expr(p);
            if (!inner->a) return NULL;
            if (!expect(p, TK_THEN, "'then' after if condition")) return NULL;
            inner->b = parse_block_until(p, thenterms, 3);
            if (!inner->b) return NULL;
            cur->c = inner;
            cur = inner;
            if (accept(p, TK_ELSE)) {
              if (check(p, TK_IF)) continue; /* another link in the chain */
              cur->c = parse_block_until(p, thenterms, 3);
              if (!cur->c) return NULL;
            }
            break;
          }
        } else {
          n->c = parse_block_until(p, thenterms, 3);
          if (!n->c) return NULL;
        }
      }
      n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close if")) return NULL;
      return n;
    }
    case TK_WHILE: {
      Node *n = nn(p, N_WHILE);
      advance(p);
      n->a = parse_expr(p);
      if (!n->a) return NULL;
      if (!expect(p, TK_DO, "'do' after while condition")) return NULL;
      static const TokenKind terms[] = {TK_END, TK_EOF};
      n->b = parse_block_until(p, terms, 2);
      if (!n->b) return NULL;
      n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close while")) return NULL;
      return n;
    }
    case TK_FOR: {
      advance(p);
      char *var = take_name(p);
      if (!var) return NULL;
      if (accept(p, TK_IN)) {
        Node *n = nn(p, N_FORIN);
        n->name = var;
        n->a = parse_expr(p);
        if (!n->a) return NULL;
        if (!expect(p, TK_DO, "'do' after for iterable")) return NULL;
        static const TokenKind terms[] = {TK_END, TK_EOF};
        n->b = parse_block_until(p, terms, 2);
        if (!n->b) return NULL;
        n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close for")) return NULL;
        return n;
      } else if (accept(p, TK_FROM)) {
        Node *n = nn(p, N_FORRANGE);
        n->name = var;
        n->a = parse_expr(p);
        if (!n->a) return NULL;
        if (!expect(p, TK_TO, "'to' in counted loop")) return NULL;
        n->b = parse_expr(p);
        if (!n->b) return NULL;
        if (accept(p, TK_BY)) {
          n->c = parse_expr(p);
          if (!n->c) return NULL;
        }
        if (!expect(p, TK_DO, "'do' after loop bounds")) return NULL;
        static const TokenKind terms[] = {TK_END, TK_EOF};
        n->d = parse_block_until(p, terms, 2);
        if (!n->d) return NULL;
        n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close for")) return NULL;
        return n;
      }
      perr(p, "expected 'in' or 'from' after loop variable");
      return NULL;
    }
    case TK_RETURN: {
      Node *n = nn(p, N_RETURN);
      advance(p);
      if (!check(p, TK_DOT_END)) {
        n->a = parse_expr(p);
        if (!n->a) return NULL;
      }
      if (!expect(p, TK_DOT_END, "'.' after return")) return NULL;
      return n;
    }
    case TK_BREAK: {
      Node *n = nn(p, N_BREAK);
      advance(p);
      if (!expect(p, TK_DOT_END, "'.' after break")) return NULL;
      return n;
    }
    case TK_CONTINUE: {
      Node *nn2 = nn(p, N_CONTINUE);
      advance(p);
      if (!expect(p, TK_DOT_END, "'.' after continue")) return NULL;
      return nn2;
    }
    case TK_RAISE: {
      Node *n = nn(p, N_RAISE);
      advance(p);
      n->a = parse_expr(p);
      if (!n->a) return NULL;
      if (!expect(p, TK_DOT_END, "'.' after raise")) return NULL;
      return n;
    }
    case TK_ATTEMPT: {
      Node *n = nn(p, N_ATTEMPT);
      advance(p);
      static const TokenKind bodyterms[] = {TK_RESCUE, TK_EOF};
      n->a = parse_block_until(p, bodyterms, 2);
      if (!n->a) return NULL;
      if (!expect(p, TK_RESCUE, "'rescue' after attempt block")) return NULL;
      /* binding form: IDENT 'as' type — only when the token after the
       * identifier is 'as' (so `rescue foo().` stays a bare rescue) */
      if (check(p, TK_IDENT)) {
        Token after = lexer_peek(&p->lx);
        if (after.kind == TK_AS) {
          n->name = take_name(p);
          if (!n->name) return NULL;
          if (!expect(p, TK_AS, "'as' after rescue binding")) return NULL;
          n->type = parse_type(p);
          if (!n->type) return NULL;
        }
      }
      static const TokenKind terms[] = {TK_END, TK_EOF};
      n->d = parse_block_until(p, terms, 2);
      if (!n->d) return NULL;
      n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close attempt")) return NULL;
      return n;
    }
    case TK_FUNCTION: {
      /* function declaration (anonymous functions only appear in
       * expression position, so a statement-level 'function' must be a
       * declaration) */
      advance(p);
      Node *n = nn(p, N_FUNCDECL);
      n->name = take_name(p);
      if (!n->name) return NULL;
      if (!parse_tparams(p, &n->tparams, &n->n_tparams)) return NULL;
      n->items = parse_params(p, &n->n_items);
      if (!n->items && n->n_items != 0) return NULL;
      if (accept(p, TK_AS)) {
        n->ret = parse_type(p);
        if (!n->ret) return NULL;
      }
      static const TokenKind terms[] = {TK_END, TK_EOF};
      n->a = parse_block_until(p, terms, 2);
      if (!n->a) return NULL;
      n->end_line = p->cur.line; /* formatter: closing end line */
      if (!expect(p, TK_END, "'end' to close function")) return NULL;
      return n;
    }
    default: {
      Node *e = parse_expr(p);
      if (!e) return NULL;
      Node *n = nn(p, N_EXPRSTMT);
      n->a = e;
      if (!expect(p, TK_DOT_END, "'.' at end of statement")) return NULL;
      return n;
    }
  }
}

Node *parse_stmt_in_block(Parser *p) { return parse_stmt(p); }

static Node *parse_block_until(Parser *p, const TokenKind *terms, int nterms) {
  if (++p->block_depth > POR_MAX_BLOCK_DEPTH) {
    perr(p, "blocks nested too deeply (limit %d)", POR_MAX_BLOCK_DEPTH);
    p->panic = 1;
    p->block_depth--;
    return NULL;
  }
  Node *r = parse_block_until_inner(p, terms, nterms);
  p->block_depth--;
  return r;
}

static Node *parse_block_until_inner(Parser *p, const TokenKind *terms, int nterms) {
  Node *block = nn(p, N_BLOCK);
  while (!p->panic && !is_term(p, terms, nterms)) {
    Node *s = parse_stmt(p);
    if (!s) return NULL;
    list_push(p, &block->items, &block->n_items, s);
  }
  block->end_line = p->cur.line; /* debugger/fmt: line of the closing keyword */
  return block;
}

/* ---- items & program -------------------------------------------------- */

static Node *parse_item(Parser *p) {
  switch (p->cur.kind) {
    case TK_USE: {
      Node *n = nn(p, N_USE);
      advance(p);
      if (check(p, TK_IDENT)) {
        n->name = take_name(p);
        if (!n->name) return NULL;
      } else if (check(p, TK_STRING)) {
        n->s = arena_strdup(p->a, p->cur.s);
        advance(p);
      } else {
        perr(p, "expected a module name or \"path\" after 'use'");
        return NULL;
      }
      if (!expect(p, TK_DOT_END, "'.' after use")) return NULL;
      return n;
    }
    case TK_TYPE: {
      Node *n = nn(p, N_TYPEDECL);
      advance(p);
      n->name = take_name(p);
      if (!n->name) return NULL;
      if (!parse_tparams(p, &n->tparams, &n->n_tparams)) return NULL;
      if (!expect(p, TK_LBRACE, "'{' after type name")) return NULL;
      if (!check(p, TK_RBRACE)) {
        do {
          Node *f = nn(p, N_PARAM); /* field: name + type */
          f->name = take_name(p);
          if (!f->name) return NULL;
          if (!expect(p, TK_AS, "'as' in field declaration")) return NULL;
          f->type = parse_type(p);
          if (!f->type) return NULL;
          list_push(p, &n->items, &n->n_items, f);
        } while (accept(p, TK_COMMA));
      }
      if (!expect(p, TK_RBRACE, "'}' to close type")) return NULL;
      return n;
    }
    case TK_NATIVE: {
      Node *n = nn(p, N_NATIVEDECL);
      advance(p);
      n->name = take_name(p);
      if (!n->name) return NULL;
      n->items = parse_params(p, &n->n_items);
      if (!n->items && n->n_items != 0) return NULL;
      if (accept(p, TK_AS)) {
        n->ret = parse_type(p);
        if (!n->ret) return NULL;
      }
      if (!expect(p, TK_DOT_END, "'.' after native declaration")) return NULL;
      return n;
    }
    default:
      return parse_stmt(p);
  }
}

void parser_init(Parser *p, const Source *src, Arena *a, DiagList *errs) {
  memset(p, 0, sizeof *p);
  p->src = src;
  p->a = a;
  p->errs = errs;
  lexer_init(&p->lx, src, errs);
  p->cur = lexer_next(&p->lx);
}

/* The parser owns its current token; release it when parsing is done so
 * error exits (which stop mid-file with a live token) do not leak. */
static void parser_finish(Parser *p) {
  token_free(&p->cur);
  memset(&p->cur, 0, sizeof p->cur);
  p->cur.kind = TK_EOF;
}

/* Error recovery: after a failed top-level item, skip to the end of the
 * broken statement (its terminating '.') so later statements can be
 * parsed and reported too. Always consumes at least one token, so the
 * parse loop can never spin. */
static void sync_top(Parser *p) {
  if (check(p, TK_EOF)) return;
  if (check(p, TK_DOT_END)) { advance(p); return; }
  advance(p);
  int guard = 0;
  while (!check(p, TK_EOF) && guard++ < 1000000) {
    if (check(p, TK_DOT_END)) { advance(p); return; }
    advance(p);
  }
}

/* Maximum syntax errors reported per file; recovery stops after this so
 * a single garbage file cannot flood the output (documented in spec §9). */
#define PARSE_MAX_ERRORS 10

Node *parse_program(Parser *p) {
  Node *prog = node_new(p->a, N_PROGRAM, 1, 1, p->src->name);
  int errors = 0;
  while (!check(p, TK_EOF)) {
    if (check(p, TK_END) || check(p, TK_ELSE) || check(p, TK_RESCUE)) {
      perr(p, "unexpected %s at top level", token_kind_name(p->cur.kind));
      if (++errors >= PARSE_MAX_ERRORS) break;
      p->panic = 0; /* let the next statement report its own error */
      sync_top(p);
      continue;
    }
    Node *item = parse_item(p);
    if (!item) {
      if (++errors >= PARSE_MAX_ERRORS) break;
      p->panic = 0;
      sync_top(p);
      continue;
    }
    list_push(p, &prog->items, &prog->n_items, item);
  }
  parser_finish(p);
  /* Contract unchanged: any syntax error => NULL (compile stops before
   * sema/codegen); recovery only exists to REPORT more of them. */
  if (p->panic || errors > 0) return NULL;
  return prog;
}

Node *parse_expression(Parser *p) {
  Node *e = parse_expr(p);
  if (p->panic) { parser_finish(p); return NULL; }
  if (!check(p, TK_DOT_END)) {
    perr(p, "expected '.' after expression");
    parser_finish(p);
    return NULL;
  }
  advance(p);
  if (!check(p, TK_EOF)) {
    perr(p, "unexpected %s after expression", token_kind_name(p->cur.kind));
    parser_finish(p);
    return NULL;
  }
  parser_finish(p);
  return e;
}
