#ifndef POR_DBG_DAP_H
#define POR_DBG_DAP_H
/* Debug Adapter Protocol server for POORIA.
 * Speaks DAP on stdin/stdout: reads framed JSON requests, drives a
 * DbgSession, writes responses and events. Used by `pordbg --dap`. */
#include "dbg_session.h"

/* Run the DAP server loop until disconnect/EOF. Returns 0 on a clean exit. */
int dbg_dap_run(void);
int dbg_dap_run_argv(int argc, char **argv);

#endif
