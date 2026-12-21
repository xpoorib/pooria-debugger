#include "lexer.h"

typedef struct { const char *word; TokenKind kind; } Kw;

static const Kw KEYWORDS[] = {
  {"use", TK_USE}, {"type", TK_TYPE}, {"function", TK_FUNCTION},
  {"native", TK_NATIVE}, {"as", TK_AS},
  {"let", TK_LET}, {"fix", TK_FIX}, {"be", TK_BE},
  {"set", TK_SET}, {"to", TK_TO},
  {"if", TK_IF}, {"then", TK_THEN}, {"else", TK_ELSE},
  {"while", TK_WHILE}, {"do", TK_DO},
  {"for", TK_FOR}, {"in", TK_IN}, {"from", TK_FROM}, {"by", TK_BY},
  {"return", TK_RETURN}, {"break", TK_BREAK}, {"continue", TK_CONTINUE},
  {"raise", TK_RAISE}, {"attempt", TK_ATTEMPT}, {"rescue", TK_RESCUE}, {"end", TK_END},
  {"and", TK_AND}, {"or", TK_OR}, {"not", TK_NOT},
  {"true", TK_TRUE}, {"false", TK_FALSE}, {"nil", TK_NIL},
};
#define N_KEYWORDS ((int)(sizeof KEYWORDS / sizeof KEYWORDS[0]))

static const char *TOKNAMES[] = {
  "end of file", "invalid character",
  "integer", "float", "string", "identifier",
  "'use'", "'type'", "'function'", "'native'", "'as'",
  "'let'", "'fix'", "'be'", "'set'", "'to'",
  "'if'", "'then'", "'else'", "'while'", "'do'",
  "'for'", "'in'", "'from'", "'by'",
  "'return'", "'break'", "'continue'", "'raise'",
  "'attempt'", "'rescue'", "'end'",
  "'and'", "'or'", "'not'", "'true'", "'false'", "'nil'",
  "'+'", "'-'", "'*'", "'/'", "'%'",
  "'=='", "'!='", "'<'", "'<='", "'>'", "'>='",
  "'('", "')'", "'['", "']'", "'{'", "'}'", "','", "':'",
  "'.'", "'.' (member)"
};
const char *token_kind_name(TokenKind k) {
  if ((int)k < 0 || (int)k >= (int)(sizeof TOKNAMES / sizeof TOKNAMES[0])) return "?token?";
  return TOKNAMES[k];
}

void token_free(Token *t) {
  if ((t->kind == TK_STRING || t->kind == TK_IDENT || t->kind == TK_ERROR) && t->s) {
    free(t->s);
    t->s = NULL;
  }
}

void lexer_init(Lexer *lx, const Source *src, DiagList *errs) {
  lx->src = src;
  lx->pos = 0;
  lx->errs = errs;
  lx->line = 1;
  lx->col = 1;
  lx->loc_pos = 0;
  lx->has_peek = 0;
  memset(&lx->peek, 0, sizeof lx->peek);
}

/* Position tracking is incremental: token starts are monotonically
 * increasing, so the counters advance from loc_pos and each source byte is
 * scanned at most once (O(file) total instead of O(offset) per token). */
static void loc_at(Lexer *lx, size_t off, int *line, int *col) {
  if (off < lx->loc_pos) { /* defensive: restart if ever called backwards */
    lx->loc_pos = 0;
    lx->line = 1;
    lx->col = 1;
  }
  const char *t = lx->src->text;
  size_t end = off < lx->src->len ? off : lx->src->len;
  for (size_t i = lx->loc_pos; i < end; i++) {
    if (t[i] == '\n') { lx->line++; lx->col = 1; } else lx->col++;
  }
  lx->loc_pos = end;
  *line = lx->line; *col = lx->col;
}

static Token mk(Lexer *lx, TokenKind k, size_t start) {
  Token t;
  memset(&t, 0, sizeof t);
  t.kind = k;
  t.off = start;
  loc_at(lx, start, &t.line, &t.col);
  t.file = lx->src->name;
  return t;
}

static void lex_err(Lexer *lx, size_t start, const char *fmt, ...) {
  if (!lx->errs) return;
  int line, col;
  loc_at(lx, start, &line, &col);
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)n + 1);
  vsnprintf(msg, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  diags_add(lx->errs, lx->src->name, line, col, "%s", msg);
  free(msg);
}

static int at_end(Lexer *lx) { return lx->pos >= lx->src->len; }
static char cur(Lexer *lx) { return at_end(lx) ? '\0' : lx->src->text[lx->pos]; }
static char peek1(Lexer *lx) { return lx->pos + 1 >= lx->src->len ? '\0' : lx->src->text[lx->pos + 1]; }
static char peek2(Lexer *lx) { return lx->pos + 2 >= lx->src->len ? '\0' : lx->src->text[lx->pos + 2]; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_alpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

/* ---- numbers ---------------------------------------------------------- */
/* Called with pos at the first digit (or '0' of 0x...). */
static Token lex_number(Lexer *lx) {
  size_t start = lx->pos;
  Buf b; buf_init(&b);
  int is_float = 0, hex = 0;

  if (cur(lx) == '0' && (peek1(lx) == 'x' || peek1(lx) == 'X') && is_hex(peek2(lx))) {
    hex = 1;
    lx->pos += 2;
    while (is_hex(cur(lx)) || cur(lx) == '_') {
      if (cur(lx) != '_') buf_putc(&b, cur(lx));
      lx->pos++;
    }
  } else {
    while (is_digit(cur(lx)) || cur(lx) == '_') {
      if (cur(lx) != '_') buf_putc(&b, cur(lx));
      lx->pos++;
    }
    /* fraction: '.' only when a digit follows (per spec §2.6) */
    if (cur(lx) == '.' && is_digit(peek1(lx))) {
      is_float = 1;
      buf_putc(&b, '.');
      lx->pos++;
      while (is_digit(cur(lx)) || cur(lx) == '_') {
        if (cur(lx) != '_') buf_putc(&b, cur(lx));
        lx->pos++;
      }
    }
    /* exponent */
    if (cur(lx) == 'e' || cur(lx) == 'E') {
      size_t save = lx->pos;
      char sign = peek1(lx);
      size_t adv = 1;
      if (sign == '+' || sign == '-') { adv = 2; }
      char after = (lx->pos + adv < lx->src->len) ? lx->src->text[lx->pos + adv] : '\0';
      if (is_digit(after)) {
        is_float = 1;
        buf_putc(&b, 'e');
        lx->pos++;
        if (sign == '+' || sign == '-') { buf_putc(&b, sign); lx->pos++; }
        while (is_digit(cur(lx)) || cur(lx) == '_') {
          if (cur(lx) != '_') buf_putc(&b, cur(lx));
          lx->pos++;
        }
      } else {
        lx->pos = save; /* not an exponent: 'e' belongs to a following ident */
      }
    }
  }

  Token t = mk(lx, is_float ? TK_FLOAT : TK_INT, start);
  if (b.len == 0) {
    lex_err(lx, start, "malformed number literal");
    t.kind = TK_ERROR;
    t.s = por_strdup("");
    return t;
  }
  if (is_float) {
    t.n = strtod(b.data, NULL);
  } else {
    char *end = NULL;
    unsigned long long v = strtoull(b.data, &end, hex ? 16 : 10);
    if (!end || *end != 0) {
      lex_err(lx, start, "invalid integer literal");
      t.kind = TK_ERROR;
      t.s = buf_take(&b);
      return t;
    }
    if (v > (unsigned long long)9223372036854775807ULL) {
      lex_err(lx, start, "integer literal out of range for Int");
      t.kind = TK_ERROR;
      t.s = buf_take(&b);
      return t;
    }
    t.i = (int64_t)v;
  }
  buf_free(&b);
  return t;
}

/* ---- strings ---------------------------------------------------------- */
static Token lex_string(Lexer *lx) {
  size_t start = lx->pos;
  lx->pos++; /* opening quote */
  Buf b; buf_init(&b);
  while (1) {
    if (at_end(lx)) {
      lex_err(lx, start, "unterminated string literal");
      buf_free(&b);
      Token t = mk(lx, TK_ERROR, start);
      t.s = por_strdup("");
      return t;
    }
    char c = cur(lx);
    if (c == '"') { lx->pos++; break; }
    if (c == '\n') { /* multi-line string allowed; keep the newline */ }
    if (c == '\\') {
      lx->pos++;
      char e = cur(lx);
      switch (e) {
        case 'n': buf_putc(&b, '\n'); break;
        case 't': buf_putc(&b, '\t'); break;
        case 'r': buf_putc(&b, '\r'); break;
        case '\\': buf_putc(&b, '\\'); break;
        case '"': buf_putc(&b, '"'); break;
        default:
          lex_err(lx, lx->pos, "unknown escape sequence '\\%c'", e ? e : '?');
          buf_free(&b);
          { Token t = mk(lx, TK_ERROR, start); t.s = por_strdup(""); return t; }
      }
      lx->pos++;
      continue;
    }
    buf_putc(&b, c);
    lx->pos++;
  }
  Token t = mk(lx, TK_STRING, start);
  t.s = buf_take(&b);
  return t;
}

/* ---- identifiers & keywords ------------------------------------------- */
static Token lex_ident(Lexer *lx) {
  size_t start = lx->pos;
  while (is_alpha(cur(lx)) || is_digit(cur(lx))) lx->pos++;
  size_t len = lx->pos - start;
  for (int i = 0; i < N_KEYWORDS; i++) {
    if (strlen(KEYWORDS[i].word) == len &&
        memcmp(KEYWORDS[i].word, lx->src->text + start, len) == 0) {
      Token t = mk(lx, KEYWORDS[i].kind, start);
      return t;
    }
  }
  Token t = mk(lx, TK_IDENT, start);
  t.s = por_strndup(lx->src->text + start, len);
  return t;
}

/* ---- the main scan ----------------------------------------------------- */
static Token scan_raw(Lexer *lx) {
  /* skip whitespace and comments */
  for (;;) {
    if (at_end(lx)) return mk(lx, TK_EOF, lx->pos);
    char c = cur(lx);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { lx->pos++; continue; }
    if (c == '#') {
      while (!at_end(lx) && cur(lx) != '\n') lx->pos++;
      continue;
    }
    break;
  }

  size_t start = lx->pos;
  char c = cur(lx);

  if (is_digit(c)) return lex_number(lx);
  if (is_alpha(c)) return lex_ident(lx);
  if (c == '"') return lex_string(lx);

  lx->pos++;
  switch (c) {
    case '+': return mk(lx, TK_PLUS, start);
    case '-': return mk(lx, TK_MINUS, start);
    case '*': return mk(lx, TK_STAR, start);
    case '/': return mk(lx, TK_SLASH, start);
    case '%': return mk(lx, TK_PERCENT, start);
    case '(': return mk(lx, TK_LPAREN, start);
    case ')': return mk(lx, TK_RPAREN, start);
    case '[': return mk(lx, TK_LBRACKET, start);
    case ']': return mk(lx, TK_RBRACKET, start);
    case '{': return mk(lx, TK_LBRACE, start);
    case '}': return mk(lx, TK_RBRACE, start);
    case ',': return mk(lx, TK_COMMA, start);
    case ':': return mk(lx, TK_COLON, start);
    case '=':
      if (cur(lx) == '=') { lx->pos++; return mk(lx, TK_EQEQ, start); }
      lex_err(lx, start, "unexpected '='; POORIA has no '=' operator (use 'set x to ...' / '==')");
      { Token t = mk(lx, TK_ERROR, start); t.s = por_strdup("="); return t; }
    case '!':
      if (cur(lx) == '=') { lx->pos++; return mk(lx, TK_BANG_EQ, start); }
      lex_err(lx, start, "unexpected '!' (did you mean '!=' or 'not'?)");
      { Token t = mk(lx, TK_ERROR, start); t.s = por_strdup("!"); return t; }
    case '<':
      if (cur(lx) == '=') { lx->pos++; return mk(lx, TK_LE, start); }
      return mk(lx, TK_LT, start);
    case '>':
      if (cur(lx) == '=') { lx->pos++; return mk(lx, TK_GE, start); }
      return mk(lx, TK_GT, start);
    case '.':
      /* member access only when an identifier character follows immediately */
      if (is_alpha(cur(lx))) return mk(lx, TK_DOT, start);
      return mk(lx, TK_DOT_END, start);
  }
  lex_err(lx, start, "unexpected character '%c'", c);
  { Token t = mk(lx, TK_ERROR, start); t.s = por_strndup(&c, 1); return t; }
}

Token lexer_next(Lexer *lx) {
  if (lx->has_peek) {
    lx->has_peek = 0;
    Token t = lx->peek;
    memset(&lx->peek, 0, sizeof lx->peek);
    return t;
  }
  return scan_raw(lx);
}

Token lexer_peek(Lexer *lx) {
  if (!lx->has_peek) {
    lx->peek = scan_raw(lx);
    lx->has_peek = 1;
  }
  return lx->peek;
}
