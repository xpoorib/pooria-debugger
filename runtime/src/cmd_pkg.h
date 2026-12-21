#ifndef POR_CMD_PKG_H
#define POR_CMD_PKG_H
/* Package-manager subcommands dispatched from cli.c.
 * Each receives the arguments AFTER the command word (argc==0 when there
 * are none) and returns the process exit code. */

int cmd_init(int argc, char **argv);
int cmd_install(int argc, char **argv);
int cmd_remove(int argc, char **argv);
int cmd_update(int argc, char **argv);
int cmd_list(int argc, char **argv);
int cmd_search(int argc, char **argv);
int cmd_info(int argc, char **argv);
int cmd_verify(int argc, char **argv);
int cmd_publish(int argc, char **argv);
int cmd_validate(int argc, char **argv);

#endif
