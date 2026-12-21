#ifndef POR_DBG_INFO_H
#define POR_DBG_INFO_H
/* Compile-time debug information collected from the sema-annotated AST.
 *
 * The collector runs inside the compiler (CompileSession.dbg_collect) after
 * codegen, so every slot number, captured flag and type is the one the
 * compiler actually assigned. Nothing here guesses at runtime layout.
 *
 * Scoping: functions own positional parameters (slots 0..n_params-1),
 * locals (in the function's frame) and captured upvalues. The module init
 * proto owns globals and any block-locals of top-level blocks. For block
 * scoped bindings the visible line range is recorded (scope_lo..scope_hi,
 * inclusive; scope_hi==0 means "to the end of the scope"); this is a
 * line-range approximation of lexical scoping (see docs/LIMITATIONS.md).
 */

#include "ast.h"
#include "bc.h"
#include "sema.h"
#include "dbg_hooks.h"

typedef struct DbgInfo DbgInfo;

typedef struct {
  char *name;
  char *type;      /* display type ("Int", "List[Text]", "Point", ...) */
  int slot;        /* local slot / upvalue index / global slot */
  int is_global;
  int is_param;
  int is_fix;
  int captured;    /* local boxed in a cell (read through OBJ_CELL) */
  int is_upval;    /* local entry that names an upvalue (slot = upvalue index) */
  int line;        /* declaration line */
  int scope_lo;    /* first line where the binding is visible */
  int scope_hi;    /* last visible line (inclusive); 0 = to end of scope */
  int is_module;   /* N_USE binding: value holds a ModuleObj */
  int slot_kind;   /* 0 plain, 1 loop variable, 2 rescue binding, 3 module */
  int param_index; /* >=0 for parameters */
} DbgVar;

typedef struct {
  int proto_idx;
  char *name;        /* display name of the function ("fib", "<anonymous>") */
  char *file;        /* source name the proto was compiled from */
  int decl_line;     /* line of the `function` keyword (0 for module init) */
  int end_line;      /* end of the body (inclusive; 0 = unknown) */
  int is_module;     /* module top-level init proto */
  int parent;        /* index of the lexically enclosing DbgFunc (-1 none) */
  int n_params;      /* positional parameters (slots 0..n_params-1) */
  char **param_names;
  DbgVar *locals;    /* parameters, locals and captured upvalues */
  int n_locals, cap_locals;
  DbgInfo *inner;    /* owner (for the image reference) */
} DbgFunc;

struct DbgInfo {
  DbgFunc *funcs;
  int n_funcs, cap_funcs;
  Image *im;         /* the image these funcs describe (not owned) */
};

/* Collector entry point (DbgCollectFn, see compile.h / dbg_hooks.h). */
void dbg_info_collect(void *info, Arena *a, Node *program, ModuleInfo *mod,
                      Image *im, int init_proto, const char *file);

DbgInfo *dbg_info_new(void);
void dbg_info_free(DbgInfo *info);
/* Look up the metadata for a proto index (NULL if none was recorded). */
DbgFunc *dbg_info_find(DbgInfo *info, int proto_idx);
/* Same, searching by source name (function name). */
DbgFunc *dbg_info_find_name(DbgInfo *info, const char *name);
/* Map a proto index back to the source file name it was compiled from. */
const char *dbg_info_file_for_proto(DbgInfo *info, int proto_idx);

#endif
