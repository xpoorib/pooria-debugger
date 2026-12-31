/* Canonical formatter for POORIA source (por fmt).
 *
 * Strategy: parse the file (syntax errors => refuse, file untouched), then
 * pretty-print the AST from scratch with a fixed layout (2-space indent,
 * one statement per line, `end` on its own line). Comments are collected
 * from the raw source with a string-aware scanner and re-emitted at their
 * original line positions relative to the statements around them, so no
 * comment is ever dropped. The printer parenthesizes by precedence so the
 * output re-parses to an equivalent AST; formatting is idempotent. */

#include "fmt.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "fs.h"
#include "parser.h"
#include "source.h"

/* ---- comments --------------------------------------------------------- */

typedef struct {
  int line;        /* 1-based line where the comment starts */
  size_t off, len; /* slice of the source text, markers included */
} Cmt;

/* Collect `#` line comments (spec 2.2), skipping string literals (a `#`
 * inside a quoted string is not a comment; multi-line strings handled). */
static Cmt *scan_comments(const char *s, size_t n, int *out_n) {
  Cmt *c = NULL;
  int len = 0, cap = 0;
  size_t i = 0;
  int line = 1;
  while (i < n) {
    char ch = s[i];
    if (ch == '"') {
      i++;
      while (i < n && s[i] != '"') {
        if (s[i] == '\\' && i + 1 < n) i++;
        else if (s[i] == '\n') line++;
        i++;
      }
      if (i < n) i++; /* closing quote */
      continue;
    }
    if (ch == '#') {
      size_t start = i;
      while (i < n && s[i] != '\n') i++;
      if (len == cap) {
        cap = cap ? cap * 2 : 16;
        c = por_realloc(c, (size_t)cap * sizeof *c);
      }
      c[len].line = line;
      c[len].off = start;
      c[len].len = i - start;
      len++;
      continue;
    }
    if (ch == '\n') line++;
    i++;
  }
  *out_n = len;
  return c;
}

/* ---- formatting context ---------------------------------------------- */

typedef struct {
  const char *src;
  Cmt *cms;
  int n_cms, ci;
  Buf out;
  int indent; /* current statement indent (in levels) */
} Fmt;

static void emit_indent(Fmt *f, int ind) {
  for (int i = 0; i < ind; i++) buf_puts(&f->out, "  ");
}

/* Emit every pending comment that starts before `line`, at indent `ind`. */
static void flush_before(Fmt *f, int line, int ind) {
  while (f->ci < f->n_cms && f->cms[f->ci].line < line) {
    emit_indent(f, ind);
    buf_write(&f->out, f->src + f->cms[f->ci].off, f->cms[f->ci].len);
    buf_putc(&f->out, '\n');
    f->ci++;
  }
}

/* Append every pending comment that starts on `line` to the current line. */
static void flush_trailing(Fmt *f, int line) {
  while (f->ci < f->n_cms && f->cms[f->ci].line == line) {
    buf_puts(&f->out, " ");
    buf_write(&f->out, f->src + f->cms[f->ci].off, f->cms[f->ci].len);
    f->ci++;
  }
}

/* ---- types ------------------------------------------------------------ */

static void fmt_type(Fmt *f, Type *t) {
  if (!t) { buf_puts(&f->out, "?"); return; }
  switch (t->kind) {
    case TY_LIST:
      buf_puts(&f->out, "List[");
      fmt_type(f, t->arg0);
      buf_putc(&f->out, ']');
      return;
    case TY_MAP:
      buf_puts(&f->out, "Map[");
      fmt_type(f, t->arg0);
      buf_puts(&f->out, ", ");
      fmt_type(f, t->arg1);
      buf_putc(&f->out, ']');
      return;
    case TY_INT: buf_puts(&f->out, "Int"); return;
    case TY_NUM: buf_puts(&f->out, "Num"); return;
    case TY_BOOL: buf_puts(&f->out, "Bool"); return;
    case TY_TEXT: buf_puts(&f->out, "Text"); return;
    case TY_VOID: buf_puts(&f->out, "Void"); return;
    case TY_NIL: buf_puts(&f->out, "Nil"); return;
    case TY_ANY: buf_puts(&f->out, "Any"); return;
    case TY_ERROR: buf_puts(&f->out, "Error"); return;
    default:
      buf_puts(&f->out, t->name ? t->name : "?");
      if (t->ntargs > 0) {
        buf_putc(&f->out, '[');
        for (int i = 0; i < t->ntargs; i++) {
          if (i) buf_puts(&f->out, ", ");
          fmt_type(f, t->targs[i]);
        }
        buf_putc(&f->out, ']');
      }
      return;
  }
}

/* ---- expressions ------------------------------------------------------ */

static int fmt_expr(Fmt *f, Node *n, int min_prec);
static int fmt_stmt(Fmt *f, Node *n, int ind);

static int op_prec(int op) {
  switch (op) {
    case TK_OR: return 1;
    case TK_AND: return 2;
    case TK_EQEQ: case TK_BANG_EQ: case TK_LT: case TK_LE:
    case TK_GT: case TK_GE: return 4;
    case TK_PLUS: case TK_MINUS: return 5;
    case TK_STAR: case TK_SLASH: case TK_PERCENT: return 6;
    default: return 0;
  }
}

static const char *op_text(int op) {
  switch (op) {
    case TK_OR: return " or ";
    case TK_AND: return " and ";
    case TK_EQEQ: return " == ";
    case TK_BANG_EQ: return " != ";
    case TK_LT: return " < ";
    case TK_LE: return " <= ";
    case TK_GT: return " > ";
    case TK_GE: return " >= ";
    case TK_PLUS: return " + ";
    case TK_MINUS: return " - ";
    case TK_STAR: return " * ";
    case TK_SLASH: return " / ";
    case TK_PERCENT: return " % ";
    default: return " ? ";
  }
}

/* Precedence of a node as printed (mirrors the parser's climb:
 * or=1 and=2 not=3 cmp=4 add=5 mul=6 unary=7 postfix=8 primary=9). */
static int node_prec(Node *n) {
  switch (n->kind) {
    case N_BINARY: return op_prec(n->op);
    case N_UNARY: return n->op == TK_NOT ? 3 : 7;
    case N_CALL: case N_INDEX: case N_MEMBER: return 8;
    default: return 9;
  }
}

static void fmt_string(Fmt *f, const char *s) {
  buf_putc(&f->out, '"');
  for (const char *p = s; *p; p++) {
    switch (*p) {
      case '"': buf_puts(&f->out, "\\\""); break;
      case '\\': buf_puts(&f->out, "\\\\"); break;
      case '\n': buf_puts(&f->out, "\\n"); break;
      case '\t': buf_puts(&f->out, "\\t"); break;
      case '\r': buf_puts(&f->out, "\\r"); break;
      default: buf_putc(&f->out, *p);
    }
  }
  buf_putc(&f->out, '"');
}

static void fmt_float(Fmt *f, double v) {
  /* Round-trip: emit the shortest representation that strtod maps back to
   * the same double, and keep it lexically a float (never an Int). */
  if (!isfinite(v)) { buf_puts(&f->out, "0.0"); return; }
  char tmp[64];
  tmp[0] = '\0';
  for (int prec = 15; prec <= 17; prec++) {
    snprintf(tmp, sizeof tmp, "%.*g", prec, v);
    if (strtod(tmp, NULL) == v) break;
  }
  buf_puts(&f->out, tmp);
  if (!strpbrk(tmp, ".eE")) buf_puts(&f->out, ".0");
}

/* Expression printer. `min_prec` is the precedence required by the parent
 * context: bind looser than that => parenthesize. */
static int fmt_expr(Fmt *f, Node *n, int min_prec) {
  if (!n) return 0;
  int prec = node_prec(n);
  int paren = prec < min_prec;
  if (paren) buf_putc(&f->out, '(');

  int ok = 1;
  switch (n->kind) {
    case N_IDENT:
      buf_puts(&f->out, n->name ? n->name : "?");
      break;
    case N_INT:
      buf_printf(&f->out, "%lld", (long long)n->i);
      break;
    case N_FLOAT:
      fmt_float(f, n->n);
      break;
    case N_STR:
      fmt_string(f, n->s ? n->s : "");
      break;
    case N_BOOL:
      buf_puts(&f->out, n->i ? "true" : "false");
      break;
    case N_NIL:
      buf_puts(&f->out, "nil");
      break;
    case N_LISTLIT:
      buf_putc(&f->out, '[');
      for (int i = 0; i < n->n_items; i++) {
        if (i) buf_puts(&f->out, ", ");
        ok = fmt_expr(f, n->items[i], 0);
        if (!ok) break;
      }
      buf_putc(&f->out, ']');
      break;
    case N_MAPLIT:
      if (n->n_items == 0) { buf_puts(&f->out, "{}"); break; }
      buf_puts(&f->out, "{ ");
      for (int i = 0; i < n->n_items && ok; i++) {
        if (i) buf_puts(&f->out, ", ");
        ok = fmt_expr(f, n->items[i], 0);
        if (!ok) break;
        buf_puts(&f->out, ": ");
        ok = fmt_expr(f, n->items2[i], 0);
      }
      buf_puts(&f->out, " }");
      break;
    case N_RECLIT:
      buf_puts(&f->out, n->name ? n->name : "?");
      if (n->n_names == 0) { buf_puts(&f->out, " {}"); break; }
      buf_puts(&f->out, " { ");
      for (int i = 0; i < n->n_names && ok; i++) {
        if (i) buf_puts(&f->out, ", ");
        buf_puts(&f->out, n->names[i]);
        buf_puts(&f->out, ": ");
        ok = fmt_expr(f, n->items[i], 0);
      }
      buf_puts(&f->out, " }");
      break;
    case N_CALL:
      ok = fmt_expr(f, n->a, 8);
      buf_putc(&f->out, '(');
      for (int i = 0; i < n->n_items && ok; i++) {
        if (i) buf_puts(&f->out, ", ");
        ok = fmt_expr(f, n->items[i], 0);
      }
      buf_putc(&f->out, ')');
      break;
    case N_INDEX:
      ok = fmt_expr(f, n->a, 8);
      buf_putc(&f->out, '[');
      ok = ok && fmt_expr(f, n->b, 0);
      buf_putc(&f->out, ']');
      break;
    case N_MEMBER:
      ok = fmt_expr(f, n->a, 8);
      buf_putc(&f->out, '.'); /* no space: the lexer needs an identifier
                                directly after '.' for member access */
      buf_puts(&f->out, n->name ? n->name : "?");
      break;
    case N_BINARY:
      /* left: parens when it binds looser; right: when it binds looser or
       * equally (all binary operators are left-associative) */
      ok = fmt_expr(f, n->a, prec);
      buf_puts(&f->out, op_text(n->op));
      ok = ok && fmt_expr(f, n->b, prec + 1);
      break;
    case N_UNARY:
      if (n->op == TK_NOT) {
        buf_puts(&f->out, "not ");
        ok = fmt_expr(f, n->a, 3);
      } else {
        buf_putc(&f->out, '-');
        ok = fmt_expr(f, n->a, 7);
      }
      break;
    case N_FUNCEXPR: {
      buf_puts(&f->out, "function(");
      for (int i = 0; i < n->n_items; i++) {
        if (i) buf_puts(&f->out, ", ");
        Node *p = n->items[i];
        buf_puts(&f->out, p->name ? p->name : "?");
        buf_puts(&f->out, " as ");
        fmt_type(f, p->type);
      }
      buf_putc(&f->out, ')');
      if (n->ret) { buf_puts(&f->out, " as "); fmt_type(f, n->ret); }
      buf_putc(&f->out, '\n');
      Node *body = n->a;
      if (body) {
        for (int i = 0; i < body->n_items && ok; i++)
          ok = fmt_stmt(f, body->items[i], f->indent + 1);
      }
      flush_before(f, n->end_line, f->indent);
      emit_indent(f, f->indent);
      buf_puts(&f->out, "end");
      break;
    }
    default:
      ok = 0; /* unsupported node: fail loudly, never drop code */
  }
  if (paren && ok) buf_putc(&f->out, ')');
  return ok;
}

/* ---- statements ------------------------------------------------------- */

/* Print a block's statements at ind (comments flushed per statement). */
static int fmt_block(Fmt *f, Node *blk, int ind) {
  if (!blk) return 1;
  for (int i = 0; i < blk->n_items; i++)
    if (!fmt_stmt(f, blk->items[i], ind)) return 0;
  return 1;
}

/* if/else-if chain: the parser shares ONE trailing `end` across the whole
 * chain, so only the outermost invocation emits it. */
static int fmt_if(Fmt *f, Node *n, int ind, const char *prefix) {
  flush_before(f, n->line, ind);
  emit_indent(f, ind);
  if (prefix) buf_puts(&f->out, prefix);
  buf_puts(&f->out, "if ");
  if (!fmt_expr(f, n->a, 0)) return 0;
  buf_puts(&f->out, " then");
  flush_trailing(f, n->line);
  buf_putc(&f->out, '\n');
  if (!fmt_block(f, n->b, ind + 1)) return 0;
  if (n->c) {
    if (n->c->kind == N_IF) {
      if (!fmt_if(f, n->c, ind, "else ")) return 0;
    } else {
      flush_before(f, n->c->line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "else");
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->c, ind + 1)) return 0;
    }
  }
  if (!prefix) { /* the outermost if of an else-if chain owns the end */
    flush_before(f, n->end_line, ind);
    emit_indent(f, ind);
    buf_puts(&f->out, "end");
    flush_trailing(f, n->end_line);
    buf_putc(&f->out, '\n');
  }
  return 1;
}

static int fmt_params(Fmt *f, Node *n) {
  buf_putc(&f->out, '(');
  for (int i = 0; i < n->n_items; i++) {
    if (i) buf_puts(&f->out, ", ");
    Node *p = n->items[i];
    buf_puts(&f->out, p->name ? p->name : "?");
    buf_puts(&f->out, " as ");
    fmt_type(f, p->type);
  }
  buf_putc(&f->out, ')');
  return 1;
}

static int fmt_stmt(Fmt *f, Node *n, int ind) {
  if (!n) return 0;
  if (n->kind == N_IF) return fmt_if(f, n, ind, NULL);

  flush_before(f, n->line, ind);
  emit_indent(f, ind);
  f->indent = ind;
  int ok = 1;
  switch (n->kind) {
    case N_LET: case N_FIX:
      buf_puts(&f->out, n->kind == N_FIX ? "fix " : "let ");
      buf_puts(&f->out, n->name ? n->name : "?");
      if (n->type) { buf_puts(&f->out, " as "); fmt_type(f, n->type); }
      buf_puts(&f->out, " be ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, ".");
      break;
    case N_SET:
      buf_puts(&f->out, "set ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, " to ");
      ok = ok && fmt_expr(f, n->b, 0);
      buf_puts(&f->out, ".");
      break;
    case N_RETURN:
      buf_puts(&f->out, "return");
      if (n->a) { buf_putc(&f->out, ' '); ok = fmt_expr(f, n->a, 0); }
      buf_puts(&f->out, ".");
      break;
    case N_BREAK:
      buf_puts(&f->out, "break.");
      break;
    case N_CONTINUE:
      buf_puts(&f->out, "continue.");
      break;
    case N_RAISE:
      buf_puts(&f->out, "raise ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, ".");
      break;
    case N_EXPRSTMT:
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, ".");
      break;
    case N_WHILE:
      buf_puts(&f->out, "while ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, " do");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->b, ind + 1)) { ok = 0; break; }
      flush_before(f, n->end_line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "end");
      flush_trailing(f, n->end_line);
      buf_putc(&f->out, '\n');
      return 1;
    case N_FORIN:
      buf_puts(&f->out, "for ");
      buf_puts(&f->out, n->name ? n->name : "?");
      buf_puts(&f->out, " in ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, " do");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->b, ind + 1)) { ok = 0; break; }
      flush_before(f, n->end_line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "end");
      flush_trailing(f, n->end_line);
      buf_putc(&f->out, '\n');
      return 1;
    case N_FORRANGE:
      buf_puts(&f->out, "for ");
      buf_puts(&f->out, n->name ? n->name : "?");
      buf_puts(&f->out, " from ");
      ok = fmt_expr(f, n->a, 0);
      buf_puts(&f->out, " to ");
      ok = ok && fmt_expr(f, n->b, 0);
      if (n->c) {
        buf_puts(&f->out, " by ");
        ok = ok && fmt_expr(f, n->c, 0);
      }
      buf_puts(&f->out, " do");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->d, ind + 1)) { ok = 0; break; }
      flush_before(f, n->end_line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "end");
      flush_trailing(f, n->end_line);
      buf_putc(&f->out, '\n');
      return 1;
    case N_ATTEMPT:
      buf_puts(&f->out, "attempt");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->a, ind + 1)) { ok = 0; break; }
      /* comments before the handler: up to the first rescue statement
       * (or the closing end when the handler is empty) */
      flush_before(f, (n->d && n->d->n_items) ? n->d->items[0]->line
                                              : n->end_line,
                   ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "rescue");
      if (n->name) {
        buf_putc(&f->out, ' ');
        buf_puts(&f->out, n->name);
        buf_puts(&f->out, " as ");
        fmt_type(f, n->type);
      }
      buf_putc(&f->out, '\n');
      if (!fmt_block(f, n->d, ind + 1)) { ok = 0; break; }
      flush_before(f, n->end_line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "end");
      flush_trailing(f, n->end_line);
      buf_putc(&f->out, '\n');
      return 1; /* already newline-terminated */
    default:
      ok = 0; /* unsupported statement: fail loudly, never drop code */
  }
  if (!ok) return 0;
  flush_trailing(f, n->line);
  buf_putc(&f->out, '\n');
  return 1;
}

/* ---- top-level items -------------------------------------------------- */

static int fmt_item(Fmt *f, Node *n, int ind) {
  if (!n) return 0;
  switch (n->kind) {
    case N_USE:
      flush_before(f, n->line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "use ");
      if (n->name) buf_puts(&f->out, n->name);
      else { buf_putc(&f->out, '"'); buf_puts(&f->out, n->s ? n->s : "");
             buf_putc(&f->out, '"'); }
      buf_puts(&f->out, ".");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      return 1;
    case N_TYPEDECL: {
      flush_before(f, n->line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "type ");
      buf_puts(&f->out, n->name ? n->name : "?");
      if (n->n_tparams > 0) {
        buf_putc(&f->out, '[');
        for (int i = 0; i < n->n_tparams; i++) {
          if (i) buf_puts(&f->out, ", ");
          buf_puts(&f->out, n->tparams[i]);
        }
        buf_putc(&f->out, ']');
      }
      buf_puts(&f->out, " {");
      for (int i = 0; i < n->n_items; i++) {
        if (i) buf_puts(&f->out, ",");
        buf_putc(&f->out, ' ');
        Node *fl = n->items[i];
        buf_puts(&f->out, fl->name ? fl->name : "?");
        buf_puts(&f->out, " as ");
        fmt_type(f, fl->type);
      }
      buf_puts(&f->out, " }");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      return 1;
    }
    case N_NATIVEDECL:
      flush_before(f, n->line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "native ");
      buf_puts(&f->out, n->name ? n->name : "?");
      if (!fmt_params(f, n)) return 0;
      if (n->ret) { buf_puts(&f->out, " as "); fmt_type(f, n->ret); }
      buf_puts(&f->out, ".");
      flush_trailing(f, n->line);
      buf_putc(&f->out, '\n');
      return 1;
    case N_FUNCDECL:
      flush_before(f, n->line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "function ");
      buf_puts(&f->out, n->name ? n->name : "?");
      if (n->n_tparams > 0) {
        buf_putc(&f->out, '[');
        for (int i = 0; i < n->n_tparams; i++) {
          if (i) buf_puts(&f->out, ", ");
          buf_puts(&f->out, n->tparams[i]);
        }
        buf_putc(&f->out, ']');
      }
      if (!fmt_params(f, n)) return 0;
      if (n->ret) { buf_puts(&f->out, " as "); fmt_type(f, n->ret); }
      buf_puts(&f->out, "\n");
      if (!fmt_block(f, n->a, ind + 1)) return 0;
      flush_before(f, n->end_line, ind);
      emit_indent(f, ind);
      buf_puts(&f->out, "end");
      flush_trailing(f, n->end_line);
      buf_putc(&f->out, '\n');
      return 1;
    default:
      return fmt_stmt(f, n, ind);
  }
}

/* ---- public entry points --------------------------------------------- */

char *por_fmt(const char *src, size_t len, const char *filename,
              DiagList *diags) {
  /* Borrow `src` and `filename`: DiagList entries point into `filename`
   * (borrowed), and the caller owns both for as long as it prints. */
  Source s;
  memset(&s, 0, sizeof s);
  s.name = (char *)filename;
  s.text = (char *)src;
  s.len = len;
  Arena a;
  arena_init(&a);
  Parser p;
  parser_init(&p, &s, &a, diags);
  Node *prog = parse_program(&p);
  if (!prog) {
    arena_free(&a);
    return NULL;
  }

  int nc = 0;
  Cmt *cms = scan_comments(src, len, &nc);

  Fmt f;
  memset(&f, 0, sizeof f);
  f.src = src;
  f.cms = cms;
  f.n_cms = nc;
  buf_init(&f.out);

  int ok = 1;
  int prev_kind = -1;
  for (int i = 0; i < prog->n_items && ok; i++) {
    Node *it = prog->items[i];
    if (i > 0) {
      int both_use = prev_kind == N_USE && it->kind == N_USE;
      int both_stmt = prev_kind != N_USE && prev_kind != N_TYPEDECL &&
                      prev_kind != N_FUNCDECL && prev_kind != N_NATIVEDECL &&
                      it->kind != N_USE && it->kind != N_TYPEDECL &&
                      it->kind != N_FUNCDECL && it->kind != N_NATIVEDECL;
      if (!both_use && !both_stmt) buf_putc(&f.out, '\n');
    }
    ok = fmt_item(&f, it, 0);
    prev_kind = it->kind;
  }
  if (ok) flush_before(&f, INT_MAX, 0);

  if (!ok) {
    buf_free(&f.out);
    free(cms);
    arena_free(&a);
    return NULL;
  }
  /* Normalized trailing newline (also covers the empty program). */
  if (f.out.len == 0 || f.out.data[f.out.len - 1] != '\n')
    buf_putc(&f.out, '\n');

  char *result = buf_take(&f.out);
  free(cms);
  arena_free(&a);
  return result;
}

/* ---- CLI driver ------------------------------------------------------- */

static int fmt_one(const char *path, int check, int *changed, int *errors) {
  Source *s = source_from_file(path);
  if (!s) {
    fprintf(stderr, "pooria fmt: cannot read '%s'\n", path);
    (*errors)++;
    return 0;
  }
  DiagList diags;
  diags_init(&diags);
  char *out = por_fmt(s->text, s->len, path, &diags);
  if (!out) {
    diags_print(&diags, stderr);
    if (diags.len == 0)
      fprintf(stderr, "pooria fmt: cannot format '%s'\n", path);
    diags_free(&diags);
    source_free(s);
    (*errors)++;
    return 0;
  }
  diags_free(&diags);
  int differs = strcmp(out, s->text) != 0;
  if (differs) {
    (*changed)++;
    printf("%s\n", path);
    if (!check) {
      char *werr = NULL;
      if (fs_write_file_atomic(path, out, strlen(out), &werr) != 0) {
        fprintf(stderr, "pooria fmt: cannot write '%s': %s\n", path,
                werr ? werr : "write failed");
        free(werr);
        free(out);
        source_free(s);
        (*errors)++;
        return 0;
      }
    }
  }
  free(out);
  source_free(s);
  return 1;
}

static int cmp_str(const void *a, const void *b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Recursively collect "*.pooria" under dir (hidden entries skipped, symbolic
 * links never followed: no traversal outside the requested tree and no
 * symlink cycles). Returns the number of directories that could not be
 * read (reported explicitly, never silently). */
static int walk_dir(const char *dir, int depth, char ***files, int *n,
                    int *cap) {
  if (depth > 64) {
    fprintf(stderr, "pooria fmt: directory depth limit reached at '%s'\n",
            dir);
    return 1;
  }
  DIR *d = opendir(dir);
  if (!d) {
    fprintf(stderr, "pooria fmt: cannot read directory '%s': %s\n", dir,
            strerror(errno));
    return 1;
  }
  int errs = 0;
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (e->d_name[0] == '.') continue;
    char *full = fs_join(dir, e->d_name);
    if (!full) continue;
    if (fs_is_symlink(full)) {
      free(full); /* never follow symlinks */
      continue;
    }
    if (fs_is_dir(full)) {
      errs += walk_dir(full, depth + 1, files, n, cap);
      free(full);
      continue;
    }
    size_t ln = strlen(e->d_name);
    /* ".pooria" is 7 chars (was ".por", 4, before the rename). */
    if (ln > 7 && strcmp(e->d_name + ln - 7, ".pooria") == 0) {
      if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *files = por_realloc(*files, (size_t)*cap * sizeof(char *));
      }
      (*files)[(*n)++] = full;
    } else {
      free(full);
    }
  }
  closedir(d);
  return errs;
}

int por_fmt_main(char **paths, int npaths, int check) {
  char **files = NULL;
  int nfiles = 0, cap = 0;
  int errors = 0;
  for (int i = 0; i < npaths; i++) {
    if (fs_is_symlink(paths[i])) {
      /* Formatting through a symlink could rewrite files outside the
       * requested tree (and an atomic replace would destroy the link). */
      fprintf(stderr, "pooria fmt: refusing to format symlink '%s'\n",
              paths[i]);
      errors++;
      continue;
    }
    if (fs_is_dir(paths[i])) {
      errors += walk_dir(paths[i], 0, &files, &nfiles, &cap);
    } else {
      if (nfiles == cap) {
        cap = cap ? cap * 2 : 16;
        files = por_realloc(files, (size_t)cap * sizeof(char *));
      }
      files[nfiles++] = por_strdup(paths[i]);
    }
  }
  if (nfiles == 0) {
    fprintf(stderr, "pooria fmt: no '.pooria' files found\n");
    free(files);
    return 2;
  }
  /* deterministic order; drop duplicate inputs */
  qsort(files, (size_t)nfiles, sizeof(char *), cmp_str);
  int w = 0;
  for (int i = 0; i < nfiles; i++) {
    if (w > 0 && strcmp(files[w - 1], files[i]) == 0) {
      free(files[i]);
      continue;
    }
    files[w++] = files[i];
  }
  nfiles = w;
  int changed = 0;
  for (int i = 0; i < nfiles; i++) {
    fmt_one(files[i], check, &changed, &errors);
    free(files[i]);
  }
  free(files);
  if (errors) return 2;
  if (check && changed) return 1;
  return 0;
}
