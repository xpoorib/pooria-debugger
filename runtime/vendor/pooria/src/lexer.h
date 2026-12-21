#ifndef POR_LEXER_H
#define POR_LEXER_H
/* POORIA lexer: character stream -> token stream. */

#include "common.h"
#include "source.h"

typedef enum {
  TK_EOF = 0,
  TK_ERROR,

  /* literals & names */
  TK_INT,      /* int64 in tok.i */
  TK_FLOAT,    /* double in tok.n */
  TK_STRING,   /* decoded UTF-8 in tok.s (owned) */
  TK_IDENT,

  /* keywords */
  TK_USE, TK_TYPE, TK_FUNCTION, TK_NATIVE, TK_AS,
  TK_LET, TK_FIX, TK_BE, TK_SET, TK_TO,
  TK_IF, TK_THEN, TK_ELSE, TK_WHILE, TK_DO,
  TK_FOR, TK_IN, TK_FROM, TK_BY,
  TK_RETURN, TK_BREAK, TK_CONTINUE, TK_RAISE,
  TK_ATTEMPT, TK_RESCUE, TK_END,
  TK_AND, TK_OR, TK_NOT,
  TK_TRUE, TK_FALSE, TK_NIL,

  /* operators & punctuation */
  TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT,
  TK_EQEQ, TK_BANG_EQ, TK_LT, TK_LE, TK_GT, TK_GE,
  TK_LPAREN, TK_RPAREN, TK_LBRACKET, TK_RBRACKET,
  TK_LBRACE, TK_RBRACE, TK_COMMA, TK_COLON,
  TK_DOT_END,  /* statement terminator '.'  */
  TK_DOT       /* member access '.' (letter/_ follows immediately) */
} TokenKind;

typedef struct {
  TokenKind kind;
  int line, col;
  size_t off;      /* byte offset in source */
  union {
    int64_t i;
    double n;
    char *s;       /* TK_STRING (owned), TK_IDENT (borrowed slice -> owned copy) */
  };
  const char *file; /* borrowed source name */
} Token;

typedef struct {
  const Source *src;
  size_t pos;
  DiagList *errs;  /* lexer errors appended here (may be NULL) */
  /* incremental line/col: counters are valid up to loc_pos; each token
   * continues the scan from there instead of rescanning from byte 0 */
  int line, col;
  size_t loc_pos;
  /* one-token lookahead */
  int has_peek;
  Token peek;
} Lexer;

void lexer_init(Lexer *lx, const Source *src, DiagList *errs);
/* Next token. On lexical error, returns TK_ERROR with message in errs and
 * advances; callers should stop at TK_ERROR or TK_EOF. */
Token lexer_next(Lexer *lx);
/* Peek the next token without consuming. */
Token lexer_peek(Lexer *lx);
void token_free(Token *t); /* frees owned payload */

const char *token_kind_name(TokenKind k);

#endif
