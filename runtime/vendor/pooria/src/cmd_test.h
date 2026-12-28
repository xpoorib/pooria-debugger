#ifndef POR_CMD_TEST_H
#define POR_CMD_TEST_H
/* `por test` — discover and run POORIA test programs.
 *
 * Test files are ordinary programs named `*_test.pooria`. A test passes
 * when it compiles cleanly and runs to completion without an uncaught
 * error (use the prelude `assert(cond, msg)` for assertions). Directories
 * are walked recursively (hidden directories such as .pooria/.git are
 * skipped); explicitly listed files are run regardless of name. */

int cmd_test(int argc, char **argv);

#endif
