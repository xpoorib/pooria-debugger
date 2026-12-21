#ifndef POR_PKGMAN_H
#define POR_PKGMAN_H
/* The package manager: projects, installation, verification, listing and
 * the bridge that makes installed packages resolvable as modules.
 *
 * Layout
 *   project:  <root>/pooria.json  <root>/pooria.lock
 *             <root>/.pooria/packages/<name>/<version>/...
 *   user:     $POORIA_HOME/cache/packages/<name>/<version>/<name>-<ver>.ppkg
 *             $POORIA_HOME/registry/...   (metadata mirror)
 *             $POORIA_HOME/config.json
 *
 * All commands print human-readable output on stdout and return 0/1;
 * failures are described through the err buffer (never with secrets). */

#include <stddef.h>
#include "manifest.h"
#include "lockfile.h"
#include "registry.h"

/* Walk upwards from from_dir looking for pooria.json; malloc'd or NULL. */
char *pkg_project_root(const char *from_dir);

/* Scaffold a new project into dir ("" or "." = cwd). */
int pkg_init(const char *dir, char *err, size_t errsz);

/* install [name[@version]] — with no name, sync everything in the manifest. */
int pkg_install(const char *add_spec, const char *registry_flag,
                int offline_flag, char *err, size_t errsz);
int pkg_remove(const char *name, const char *registry_flag,
               char *err, size_t errsz);
int pkg_update(const char *name_or_null, const char *registry_flag,
               char *err, size_t errsz);
int pkg_list(char *err, size_t errsz);
int pkg_verify(char *err, size_t errsz);
int pkg_search(const char *query, const char *registry_flag,
               char *err, size_t errsz);
int pkg_info(const char *name, const char *registry_flag,
             char *err, size_t errsz);

/* Prepare a release: validate, pack dist/<name>-<ver>.ppkg, write the
 * checksum and release metadata. With upload=0 this never touches the
 * network; with upload=1 it requires GitHub CLI authentication. */
int pkg_publish(int upload, char *err, size_t errsz);

/* Validate manifests/lockfiles/registry documents/archives at the given
 * paths (files or directories). Prints findings; returns nonzero on error. */
int pkg_validate_paths(char **paths, int npaths, char *err, size_t errsz);

/* Module bridge (compile.c use_hook): when a bare `use name.` is not a
 * standard-library module, look for an installed package of that name in
 * the importing file's project. Returns a malloc'd source text (caller
 * frees) and malloc'd key/source-name, or NULL if nothing matches. */
char *pkg_module_source(const char *name, const char *from_dir,
                        char **out_key, char **out_src_name);

#endif
