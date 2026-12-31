#ifndef POR_DBG_SESSION_H
#define POR_DBG_SESSION_H
/* POORIA debug session engine.
 *
 * Owns the debugger's CompileSession, Image, DbgInfo and the VM, and
 * installs the runtime hooks (DbgHooks) on the VM. All execution is the
 * real POORIA VM: the hooks only observe and may block (breakpoints,
 * stepping, pause). Expression evaluation (watch / console / conditions)
 * is compiled by the real compiler and executed by the real VM.
 *
 * Frontends (DAP adapter in dbg_dap.c, terminal UI in dbg_cli.c) drive the
 * session through this API and receive events through DbgFrontend.
 */

#include "compile.h"
#include "vm.h"
#include "dbg_info.h"
#include "dbg_wire.h"
#include "fs.h"

#define DBG_THREAD_ID 1

/* Scope kinds for dbg_session_scope_ref. */
enum { DBG_SCOPE_LOCALS = 0, DBG_SCOPE_GLOBALS = 1, DBG_SCOPE_MODULES = 2 };

typedef enum {
  DBG_STOP_NONE = 0,
  DBG_STOP_BREAKPOINT,
  DBG_STOP_STEP,
  DBG_STOP_EXCEPTION,
  DBG_STOP_PAUSE,
  DBG_STOP_ENTRY
} DbgStopReason;

typedef enum {
  DBG_STEP_NONE = 0,
  DBG_STEP_IN,
  DBG_STEP_OVER,
  DBG_STEP_OUT,
  DBG_STEP_INSTR /* one instruction (stepping granularity: instruction) */
} DbgStepMode;

/* return value of DbgFrontend.wait */
typedef enum {
  DBG_WAIT_RESUME = 0, /* frontend resumed the session */
  DBG_WAIT_TERMINATE,
  DBG_WAIT_RESTART
} DbgWaitResult;

/* output categories */
enum { DBG_OUT_STDOUT = 0, DBG_OUT_STDERR = 1, DBG_OUT_CONSOLE = 2 };

/* ---- breakpoints ------------------------------------------------------ */
typedef struct {
  int id;
  int verified;
  int line;       /* resolved source line (0 when unverified) */
  char *message;  /* reason when unverified (owned, may be NULL) */
} DbgBpResult;

typedef struct {
  int line; /* 1-based */
  const char *condition;
  const char *hit_condition;
  const char *log_message;
} DbgSrcBpRequest;

typedef struct {
  const char *name;
  const char *condition;
  const char *hit_condition;
} DbgFuncBpRequest;

typedef struct {
  const char *instruction_ref;
  long long offset;
  const char *condition;
  const char *hit_condition;
} DbgInsnBpRequest;

typedef struct {
  int id;
  char *file; /* normalized absolute path (owned) for source breakpoints */
  int line;   /* requested line */
  int actual_line;
  int verified;
  int proto_idx; /* resolved proto for source / instruction breakpoints */
  char *message;
  char *condition;
  char *hit_condition;
  char *log_message;
  long hits;
  int is_function;
  char *func_name;
  int is_instruction;
  int inst_proto;
  int inst_off;
  char *inst_ref;
  int cond_error_reported;
} DbgBreakpoint;

/* ---- inspection ------------------------------------------------------- */
typedef struct {
  int id; /* frame id == vm frame index + 1 */
  int vm_index;
  char *name;
  char *file;        /* normalized path, or NULL for stdlib/synthetic */
  char *source_name; /* display name ("std:Math", "<repl>", ...) */
  int line;
  int column;
  int module_idx;
  int is_module_init;
  char *instruction_ref; /* "<proto_idx>:<offset>" */
} DbgFrameInfo;

typedef struct {
  char *name;
  char *value;
  char *type;
  int variables_ref; /* 0 = leaf */
  char *eval_name;   /* may be NULL */
  int named_count;   /* -1 = unknown */
  int indexed_count; /* -1 = unknown */
} DbgVariable;

typedef struct {
  DbgVariable *items;
  int n, cap;
} DbgVarList;

void dbg_varlist_init(DbgVarList *l);
void dbg_varlist_free(DbgVarList *l);

typedef struct {
  char *name;
  int variables_ref;
  int named_count; /* -1 unknown */
  int indexed_count;
  int expensive;
} DbgScope;

typedef struct {
  int ok;
  char *value;
  char *type;
  int variables_ref;
  char *error;
  /* The evaluated VM value itself (valid when has_value). Not owned: the
   * session roots it through the variables reference created for a
   * composite result in dbg_session_evaluate(). */
  Value result_value;
  int has_value;
} DbgEvalResult;

typedef struct {
  int proto_idx;
  int offset;
  int next_offset;
  int line;
  char *bytes; /* base64 of the instruction bytes */
  char *text;  /* disassembly text */
  char *symbol;
  char *file;
  char *source_name;
} DbgInsn;

typedef struct {
  DbgStopReason reason;
  int bp_id;
  int frame_idx; /* vm frame index (top frame at the stop) */
  char *file;
  char *source_name;
  int line;
  char *func_name;
  int is_exception;
  char *exc_kind;
  char *exc_message;
  int exc_will_be_caught;
} DbgStopInfo;

typedef struct {
  void *ud;
  /* program / debugger output. category: DBG_OUT_* */
  void (*output)(void *ud, const char *text, int len, int category);
  /* execution stopped; *info is valid during the callback and while the
   * frontend waits (dbg_session_stop_info). */
  void (*stopped)(void *ud, const DbgStopInfo *info);
  /* execution resumed after a stop */
  void (*continued)(void *ud);
  /* the program finished (after run; restart is handled by the session) */
  void (*terminated)(void *ud, int exit_code, int had_error);
  /* breakpoint verification changed (e.g. program recompiled) */
  void (*breakpoints)(void *ud);
  /* called periodically while the program runs: drain pending input */
  void (*poll)(void *ud);
  /* called while stopped: process commands/requests until resumed */
  DbgWaitResult (*wait)(void *ud);
} DbgFrontend;

typedef struct DbgSession DbgSession;

/* ---- session ---------------------------------------------------------- */
DbgSession *dbg_session_new(void);
void dbg_session_free(DbgSession *s);
void dbg_session_set_frontend(DbgSession *s, const DbgFrontend *fe);

/* Program configuration. `path` is the entry .pooria file. `stdin_path`
 * feeds the program's input()/read_line(); `input_text` (if set) is used
 * when stdin_path is NULL. `use_stdin` selects the process stdin as the
 * program's input (terminal debugger only; never in DAP mode). */
int dbg_session_set_program(DbgSession *s, const char *path,
                            const char *stdin_path, char **err);
void dbg_session_set_input_text(DbgSession *s, const char *text);
void dbg_session_set_use_stdin(DbgSession *s, int use);
/* Compile the program (no VM yet). Returns 0 or -1 with *err (malloc'd). */
int dbg_session_compile(DbgSession *s, char **err);
/* Compile (if needed), create the VM and attach the debugger hooks. */
int dbg_session_prepare(DbgSession *s, char **err);
/* Run the program until it ends. Handles restart requests internally by
 * recompiling. Returns the exit code; *had_error is set when the program
 * ended with an uncaught error. */
int dbg_session_run(DbgSession *s, int *had_error);

/* Resume control (called by the frontend while stopped). */
void dbg_session_resume_continue(DbgSession *s);
void dbg_session_resume_step(DbgSession *s, DbgStepMode mode);
void dbg_session_request_pause(DbgSession *s);
void dbg_session_request_terminate(DbgSession *s, int exit_code);
void dbg_session_request_restart(DbgSession *s);
void dbg_session_set_stop_on_entry(DbgSession *s, int on);
int dbg_session_is_stopped(DbgSession *s);
int dbg_session_is_running(DbgSession *s);

/* Breakpoints. Each setter replaces the previous set of its kind. `out`
 * receives a malloc'd array of results (free with dbg_bp_results_free). */
int dbg_session_set_source_breakpoints(DbgSession *s, const char *file,
                                       const DbgSrcBpRequest *reqs, int n,
                                       DbgBpResult **out);
int dbg_session_set_function_breakpoints(DbgSession *s,
                                         const DbgFuncBpRequest *reqs, int n,
                                         DbgBpResult **out);
int dbg_session_set_instruction_breakpoints(DbgSession *s,
                                            const DbgInsnBpRequest *reqs,
                                            int n, DbgBpResult **out);
void dbg_bp_results_free(DbgBpResult *r, int n);
void dbg_session_set_exception_filters(DbgSession *s, int stop_uncaught,
                                       int stop_raised);
int dbg_session_exception_uncaught(const DbgSession *s);
int dbg_session_exception_raised(const DbgSession *s);
int dbg_session_breakpoints(DbgSession *s, DbgBreakpoint **out);
void dbg_session_free_bp_list(DbgBreakpoint *b, int n);
/* Executable breakpoint locations in `file` at or after `line`, derived
 * from the compiled protos' line tables (the same tables breakpoints
 * resolve against). Returns the count (0 or 1: the first executable line
 * >= `line`) and stores a malloc'd array in *out_lines (free with free()).
 * An unknown file or a line past the last executable line returns 0. */
int dbg_session_breakpoint_locations(DbgSession *s, const char *file, int line,
                                     int **out_lines);
/* Look up the breakpoint that produced the current stop (or NULL). */
const DbgBreakpoint *dbg_session_find_bp(const DbgSession *s, int id);
/* Remove one breakpoint by id (returns 1 when it existed). */
int dbg_session_delete_breakpoint(DbgSession *s, int id);
/* Set or clear the condition of breakpoint `id` (1 when it existed). */
int dbg_session_set_breakpoint_condition(DbgSession *s, int id,
                                         const char *condition);
/* Set a conditioned source breakpoint at file:line, keeping the file's
 * other breakpoints (terminal debugger). */
int dbg_session_condition_source_bp(DbgSession *s, const char *file, int line,
                                    const char *condition);

/* Inspection (valid while stopped). */
int dbg_session_stack(DbgSession *s, DbgFrameInfo **out);
void dbg_session_free_frames(DbgFrameInfo *f, int n);
/* scope variablesReference (0 on error) */
int dbg_session_scope_ref(DbgSession *s, int frame_id, int kind);
int dbg_session_variables(DbgSession *s, int ref, DbgVarList *out);
/* Evaluate an expression (or statements when `allow_statements`) in frame
 * `frame_id` (0 = top frame). Returns 0 on success. */
int dbg_session_evaluate(DbgSession *s, int frame_id, const char *expr,
                         int allow_statements, DbgEvalResult *out);
void dbg_eval_result_free(DbgEvalResult *r);
/* Assign `value_expr` (evaluated in the stop frame) to a child of `ref`
 * (a scope reference or a value reference). */
int dbg_session_set_variable(DbgSession *s, int ref, const char *name,
                             const char *value_expr, DbgEvalResult *out);
const DbgStopInfo *dbg_session_stop_info(DbgSession *s);

/* Sources. */
int dbg_session_sources(DbgSession *s, char ***paths, int *n);
void dbg_session_free_sources(char **paths, int n);
/* Text of a source by normalized path or "std:Name"; malloc'd. */
char *dbg_session_source_text(DbgSession *s, const char *path_or_name,
                              char **resolved_name);

/* Bytecode / execution inspection. */
int dbg_session_disassemble(DbgSession *s, const char *instruction_ref,
                            long long byte_offset, long long insn_offset,
                            int count, DbgInsn **out);
void dbg_session_free_insns(DbgInsn *ins, int n);
/* VM and heap statistics as name/value pairs. */
void dbg_session_vm_stats(DbgSession *s, DbgVarList *out);

/* Path helpers. */
char *dbg_path_normalize(const char *path); /* malloc'd absolute path */

Image *dbg_session_image(DbgSession *s);
struct DbgInfo *dbg_session_info(DbgSession *s);
VM *dbg_session_vm(DbgSession *s);
/* Configuration accessors used by the DAP adapter. */
const char *dbg_session_program_path(DbgSession *s);
int dbg_session_exit_code(DbgSession *s);

#endif
