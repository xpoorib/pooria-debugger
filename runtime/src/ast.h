#ifndef POR_AST_H
#define POR_AST_H
/* POORIA abstract syntax tree and type representations. */

#include "common.h"
#include "lexer.h"

/* ================= Types ============================================== */

typedef enum {
  TY_INT, TY_NUM, TY_BOOL, TY_TEXT, TY_VOID, TY_NIL,
  TY_ANY, TY_FUNC, TY_ERROR,
  TY_LIST, TY_MAP, TY_RECORD, TY_MODULE,
  TY_NAMED,  /* unresolved name (pre-sema), may carry targs */
  TY_PARAM,  /* type variable T inside a generic declaration (post-sema) */
  TY_POISON  /* error marker: suppresses cascading diagnostics */
} TypeKind;

typedef struct RecordDef RecordDef;
typedef struct ModuleInfo ModuleInfo;
typedef struct Type Type;

struct Type {
  TypeKind kind;
  Type *arg0, *arg1;    /* List: arg0=elem. Map: arg0=key, arg1=value. */
  char *name;           /* TY_NAMED / TY_RECORD / TY_PARAM display name */
  RecordDef *rec;       /* TY_RECORD */
  ModuleInfo *mi;       /* TY_MODULE */
  Type **targs;         /* TY_RECORD/TY_NAMED: bound type arguments
                           (Box[Int]); NULL + ntargs==0 for plain types */
  int ntargs;
};

typedef struct {
  char *name;
  Type **ptypes;        /* borrowed from Node */
  int nparams;
  Type *ret;
  char **tparams;       /* generic parameter names; NULL if not generic */
  int n_tparams;
} FuncSig;

struct RecordDef {
  char *name;
  char **field_names;
  int *field_len;
  int nfields;
  Type **field_types;   /* compiler side; NULL at runtime */
  char **tparams;       /* generic parameter names (Box[T]); may be NULL */
  int n_tparams;
  int global_idx;       /* index in the image record table */
  ModuleInfo *owner;
};

/* Symbol information exported by a module to importers. */
typedef enum { SYM_VALUE, SYM_FUNCTION, SYM_TYPE, SYM_MODULE } SymKind;
typedef struct {
  char *name;
  SymKind kind;
  Type *ty;             /* value type, or module type */
  FuncSig *sig;         /* SYM_FUNCTION */
  RecordDef *rec;       /* SYM_TYPE */
  int is_fix;           /* immutable */
  int slot;             /* global slot (-1 for types) */
} Sym;

struct ModuleInfo {
  char *name;           /* display name ("Math", "helpers", "main") */
  char *path;           /* file path or NULL for stdlib/main */
  Sym *syms;
  int n_syms;
  int module_idx;       /* index in the image module table */
  int n_globals;        /* global slot count */
};

/* ================= AST nodes ========================================== */

typedef enum {
  N_PROGRAM, N_USE, N_TYPEDECL, N_FUNCDECL, N_NATIVEDECL, N_PARAM,
  N_LET, N_FIX, N_SET, N_EXPRSTMT,
  N_IF, N_WHILE, N_FORIN, N_FORRANGE,
  N_RETURN, N_BREAK, N_CONTINUE, N_RAISE, N_ATTEMPT,
  N_BLOCK,
  N_BINARY, N_UNARY, N_CALL, N_INDEX, N_MEMBER, N_IDENT,
  N_INT, N_FLOAT, N_STR, N_BOOL, N_NIL,
  N_LISTLIT, N_MAPLIT, N_RECLIT, N_FUNCEXPR,
  N_WIDEN          /* sema-inserted Int -> Num conversion (never parsed) */
} NodeKind;

/* How an identifier resolved (sema). */
typedef enum {
  RES_NONE = 0, RES_LOCAL, RES_UPVAL, RES_GLOBAL, RES_MODULE
} ResKind;

typedef struct Node Node;
struct Node {
  NodeKind kind;
  int line, col;
  const char *file;

  char *name;           /* ident/decl/member/use name */
  char *s;              /* string literal / use path */
  int64_t i;            /* int literal, bool value, misc */
  double n;             /* float literal */
  int op;               /* TokenKind of operator */
  int flag;             /* misc flags (e.g. REPL print_result) */

  Type *type;           /* annotation (in) / inferred type (out) */

  Node *a, *b, *c, *d;  /* child slots (meaning depends on kind) */
  int end_line;      /* line of the closing 'end' (block constructs;
                        0 when not recorded) */

  Node **items; int n_items;
  Node **items2; int n_items2;   /* second list (map values) */
  char **names; int n_names;     /* name list (record literal fields) */

  Type **ptypes; int nparams;    /* function signature */
  Type *ret;
  char **tparams; int n_tparams; /* generic parameters (decl forms) */

  /* --- sema annotations --- */
  ResKind res;
  int slot;             /* local slot / upval index / global slot / module idx */
  int is_cell;          /* local binding is boxed in a cell */
  int captured;         /* (on N_LET/N_PARAM) this binding is captured */
  RecordDef *rec;       /* resolved record type (N_TYPEDECL, N_RECLIT) */
  struct FuncInfo *fi;  /* (N_FUNCDECL/N_FUNCEXPR/NATIVEDECL) slot/capture info */
  ModuleInfo *mod;      /* N_USE: imported module; N_IDENT RES_MODULE */
  FuncSig *sig;         /* resolved function signature (callee ident/member) */
  int *ord;             /* N_RECLIT: ord[i] = declaration index of literal field i */
  int proto_idx;        /* debugger: proto emitted for N_PROGRAM/N_FUNCDECL/
                           N_FUNCEXPR (set by codegen; -1/unset otherwise) */
};

Node *node_new(Arena *a, NodeKind kind, int line, int col, const char *file);

/* ---- shared helpers ------------------------------------------------- */
const char *node_kind_name(NodeKind k);

/* Type constructors (arena-allocated, primitives are per-arena singletons) */
Type *type_int(Arena *a);
Type *type_num(Arena *a);
Type *type_bool(Arena *a);
Type *type_text(Arena *a);
Type *type_void(Arena *a);
Type *type_nil(Arena *a);
Type *type_any(Arena *a);
Type *type_func(Arena *a);
Type *type_error(Arena *a);   /* the Error value type */
Type *type_poison(Arena *a);  /* type-check failure marker */
Type *type_list(Arena *a, Type *elem);
Type *type_map(Arena *a, Type *k, Type *v);
Type *type_record(Arena *a, RecordDef *rec);
Type *type_module(Arena *a, ModuleInfo *mi);
Type *type_named(Arena *a, const char *name);
Type *type_param(Arena *a, const char *name);  /* generic type variable */
Type *type_record_targs(Arena *a, RecordDef *rec, Type **targs, int n);

int type_eq(Type *x, Type *y);          /* structural equality */
int type_compatible(Type *want, Type *got); /* spec §5.3 "want accepts got" */
int type_assignable(Type *want, Type *got); /* strict: assignment/args */
char *type_to_string(Arena *a, Type *t);

#endif
