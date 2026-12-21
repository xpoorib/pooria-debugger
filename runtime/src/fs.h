#ifndef POR_FS_H
#define POR_FS_H
/* Small portable filesystem helpers for the package manager.
 * Paths use '/' separators (accepted by the Windows C runtime too);
 * no symlink creation or following is ever performed. */

#include <stddef.h>

int fs_exists(const char *path);
int fs_is_dir(const char *path);
int fs_is_file(const char *path);
long fs_file_size(const char *path); /* -1 on error */

int fs_mkdir_p(const char *path); /* 0 on success */
char *fs_join(const char *a, const char *b); /* malloc'd "a/b" */
char *fs_dirname(const char *path);          /* malloc'd */
char *fs_basename(const char *path);         /* malloc'd */

/* Whole-file IO. read returns a malloc'd NUL-terminated buffer. */
char *fs_read_file(const char *path, size_t *out_len);
int fs_write_file(const char *path, const void *data, size_t len);

int fs_is_symlink(const char *path); /* lstat-based; always 0 on Windows */

/* Whole-file read with a hard size cap (bytes). Returns a malloc'd
 * NUL-terminated buffer, or NULL with *err (malloc'd, caller frees)
 * set to a short reason: open / stat / not-regular / size / read. */
char *fs_read_file_max(const char *path, size_t max, size_t *out_len,
                       char **err);

/* Write len bytes to path atomically: create <path>.XXXXXX in the same
 * directory, write, fsync, then rename over the target (replacing it).
 * Existing permissions are preserved where the OS allows. On any failure
 * the temporary file is removed, the target is untouched, and *err (when
 * non-NULL) receives a malloc'd reason. Returns 0 on success. */
int fs_write_file_atomic(const char *path, const void *data, size_t len,
                         char **err);

int fs_rename(const char *from, const char *to);
int fs_remove_file(const char *path);
int fs_rm_rf(const char *path); /* recursive; never follows symlinks */

/* Walk from_dir upwards looking for a marker file; returns the directory
 * containing it (malloc'd) or NULL. */
int fs_find_root(const char *from_dir, const char *marker, char **out_root);

/* $POORIA_HOME, else $HOME/.pooria, else $USERPROFILE/.pooria, else ./.pooria */
char *fs_pooria_home(void);

/* ---- expansion (spec 12.5) ------------------------------------------ */
/* Copy a regular file (streamed through a sibling temp file, then
 * renamed over `to`). Returns 0 or -1 with *err (malloc'd) set. */
int fs_copy(const char *from, const char *to, char **err);
/* Remove an empty directory. Returns 0 or -1 with *err set. */
int fs_rmdir(const char *path, char **err);
/* Lexical path normalization: collapses "//", "." and ".." (never
 * touching the filesystem, so symlinks are NOT resolved), converts
 * backslashes to slashes on Windows, keeps a leading "/" and a drive
 * prefix. "" and "." normalize to ".". Caller frees. */
char *fs_normalize(const char *path);
/* Create an empty private temp file/dir and return its path
 * (caller frees; the caller owns cleanup). NULL on failure. */
char *fs_temp_file(void);
char *fs_temp_dir(void);
/* Current working directory (malloc'd) or NULL. */
char *fs_cwd(void);
/* Modification time (epoch seconds) or -1. */
long long fs_mtime(const char *path);
/* Advisory exclusive lock on `path` (created if missing). Returns 0
 * when held (or already held by this process), -1 on failure or
 * after timeout_ms of retries (0 = single try). See fs.c notes. */
int fs_lock(const char *path, int timeout_ms);
/* Release a lock taken by fs_lock. Returns 0, or -1 if not held. */
int fs_unlock(const char *path);

#endif
