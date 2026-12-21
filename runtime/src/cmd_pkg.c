/* The `por` package-manager command layer: flag parsing and output for
 * init/install/remove/update/list/search/info/verify/publish/validate. */
#include "cmd_pkg.h"

#include <stdio.h>
#include <string.h>

#include "pkgman.h"

#define CMD_ERR 512

static int fail(const char *err) {
  if (err && err[0]) fprintf(stderr, "pooria: %s\n", err);
  return 1;
}

/* Shared flag scan: --registry <url> and --offline may appear anywhere.
 * Positional arguments are collected into pos[0..maxpos). Returns the
 * number of positionals, or -1 on a usage error (already printed). */
static int scan_flags(int argc, char **argv, const char **registry,
                      int *offline, const char **pos, int maxpos,
                      const char *cmd) {
  *registry = NULL;
  if (offline) *offline = 0;
  int npos = 0;
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--registry") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "por %s: --registry needs a URL\n", cmd);
        return -1;
      }
      *registry = argv[++i];
    } else if (offline && strcmp(argv[i], "--offline") == 0) {
      *offline = 1;
    } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      fprintf(stderr, "see 'por help' for usage\n");
      return -1;
    } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
      fprintf(stderr, "por %s: unknown option '%s'\n", cmd, argv[i]);
      return -1;
    } else {
      if (npos == maxpos) {
        fprintf(stderr, "por %s: too many arguments\n", cmd);
        return -1;
      }
      pos[npos++] = argv[i];
    }
  }
  return npos;
}

int cmd_init(int argc, char **argv) {
  if (argc > 1) {
    fprintf(stderr, "usage: por init [directory]\n");
    return 2;
  }
  char err[CMD_ERR] = "";
  if (pkg_init(argc == 1 ? argv[0] : NULL, err, sizeof err) != 0)
    return fail(err);
  return 0;
}

int cmd_install(int argc, char **argv) {
  const char *registry = NULL;
  int offline = 0;
  const char *pos[2];
  int n = scan_flags(argc, argv, &registry, &offline, pos, 1, "install");
  if (n < 0) return 2;
  char err[CMD_ERR] = "";
  if (pkg_install(n ? pos[0] : NULL, registry, offline, err, sizeof err) != 0)
    return fail(err);
  return 0;
}

int cmd_remove(int argc, char **argv) {
  const char *registry = NULL;
  const char *pos[2];
  int n = scan_flags(argc, argv, &registry, NULL, pos, 1, "remove");
  if (n < 0) return 2;
  if (n != 1) {
    fprintf(stderr, "usage: por remove <name> [--registry URL]\n");
    return 2;
  }
  char err[CMD_ERR] = "";
  if (pkg_remove(pos[0], registry, err, sizeof err) != 0) return fail(err);
  return 0;
}

int cmd_update(int argc, char **argv) {
  const char *registry = NULL;
  const char *pos[2];
  int n = scan_flags(argc, argv, &registry, NULL, pos, 1, "update");
  if (n < 0) return 2;
  char err[CMD_ERR] = "";
  if (pkg_update(n ? pos[0] : NULL, registry, err, sizeof err) != 0)
    return fail(err);
  return 0;
}

int cmd_list(int argc, char **argv) {
  (void)argv;
  if (argc != 0) {
    fprintf(stderr, "usage: por list\n");
    return 2;
  }
  char err[CMD_ERR] = "";
  int rc = pkg_list(err, sizeof err);
  if (rc != 0 && err[0]) fprintf(stderr, "pooria: %s\n", err);
  return rc;
}

int cmd_search(int argc, char **argv) {
  const char *registry = NULL;
  const char *pos[2];
  int n = scan_flags(argc, argv, &registry, NULL, pos, 1, "search");
  if (n < 0) return 2;
  char err[CMD_ERR] = "";
  if (pkg_search(n ? pos[0] : "", registry, err, sizeof err) != 0)
    return fail(err);
  return 0;
}

int cmd_info(int argc, char **argv) {
  const char *registry = NULL;
  const char *pos[2];
  int n = scan_flags(argc, argv, &registry, NULL, pos, 1, "info");
  if (n < 0) return 2;
  if (n != 1) {
    fprintf(stderr, "usage: por info <name> [--registry URL]\n");
    return 2;
  }
  char err[CMD_ERR] = "";
  if (pkg_info(pos[0], registry, err, sizeof err) != 0) return fail(err);
  return 0;
}

int cmd_verify(int argc, char **argv) {
  (void)argv;
  if (argc != 0) {
    fprintf(stderr, "usage: por verify\n");
    return 2;
  }
  char err[CMD_ERR] = "";
  if (pkg_verify(err, sizeof err) != 0) return fail(err);
  return 0;
}

int cmd_publish(int argc, char **argv) {
  int upload = 0;
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--upload") == 0) upload = 1;
    else {
      fprintf(stderr, "usage: por publish [--upload]\n");
      return 2;
    }
  }
  char err[CMD_ERR] = "";
  if (pkg_publish(upload, err, sizeof err) != 0) return fail(err);
  return 0;
}

int cmd_validate(int argc, char **argv) {
  char err[CMD_ERR] = "";
  char *dot = ".";
  char **paths = argc > 0 ? argv : &dot;
  int n = argc > 0 ? argc : 1;
  if (pkg_validate_paths(paths, n, err, sizeof err) != 0) return fail(err);
  return 0;
}
