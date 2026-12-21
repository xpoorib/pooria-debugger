#ifndef POR_PARSER_H
#define POR_PARSER_H
/* POORIA parser: token stream -> AST. Recursive descent, fail-fast. */

#include "common.h"
#include "ast.h"
#include "lexer.h"
#include "source.h"

typedef struct {
  Lexer lx;
  Token cur;
  Arena *a;
  DiagList *errs;
  const Source *src;
  int panic;
  int at_eof;   /* panic happened at EOF (REPL: input may be incomplete) */
  int expr_depth;  /* recursion guards: fail cleanly instead of overflowing
                      the C stack on adversarial/deeply-nested input */
  int block_depth;
} Parser;

void parser_init(Parser *p, const Source *src, Arena *a, DiagList *errs);
/* Parse a whole program. Returns NULL on error (errors in *errs). */
Node *parse_program(Parser *p);

/* Parse a single expression (REPL / tests). NULL on error. */
Node *parse_expression(Parser *p);

#endif
