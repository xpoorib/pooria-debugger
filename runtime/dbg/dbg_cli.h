#ifndef POR_DBG_CLI_H
#define POR_DBG_CLI_H
/* Terminal (gdb-style) debugger frontend for POORIA. Reads commands from
 * stdin while the program is stopped, prints source context, stack traces,
 * variables and evaluation results to stdout. Used by `pordbg` without
 * --dap. */
#include "dbg_session.h"

/* Run the session with the terminal frontend. Returns the program's exit
 * code (or 0 when the user quit while stopped). */
int dbg_cli_run(DbgSession *s);

/* Print the command reference. */
void dbg_cli_help(void);

/* Add a breakpoint from a CLI spec ("<line>", "<file>:<line>" or a function
 * name), keeping previously set breakpoints. Prints the result to stdout.
 * Returns 1 when the breakpoint was created and verified. */
int dbg_cli_add_breakpoint(DbgSession *s, const char *spec);

#endif
