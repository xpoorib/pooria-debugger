#ifndef POR_ZIP_H
#define POR_ZIP_H
/* .ppkg package archives: ZIP-compatible, STORED (uncompressed) entries.
 *
 * v1 supports the "stored" method only — our own `por publish` and
 * `por validate` write it, and plain `zip -0 -r` produces compatible
 * archives. Deflated entries are rejected with a clear message (documented
 * limitation, docs/package-format.md).
 *
 * Extraction is hostile-input hardened: path traversal, absolute paths,
 * drive letters, backslashes, symlinks, duplicate entries, CRC mismatches,
 * oversized entries/archives and entry-count bombs are all rejected. Files
 * are always created without execute permissions. */

#include <stddef.h>
#include <stdint.h>

#define ZIP_MAX_ENTRIES 1024
#define ZIP_MAX_FILE    (32u * 1024u * 1024u)   /* 32 MiB per entry */
#define ZIP_MAX_TOTAL   (64u * 1024u * 1024u)   /* 64 MiB per archive */
#define ZIP_MAX_NAME    512

/* Extract a whole archive into dest_dir (created if needed). */
int zip_extract(const uint8_t *data, size_t len, const char *dest_dir,
                char *err, size_t errsz);

/* Read a single entry into a malloc'd buffer (NUL-terminated for text).
 * Returns 0 on success. */
int zip_read_entry(const uint8_t *data, size_t len, const char *name,
                   uint8_t **out, size_t *out_len, char *err, size_t errsz);

/* 1 when the archive contains the named entry. */
int zip_has_entry(const uint8_t *data, size_t len, const char *name);

typedef struct {
  const char *arcname; /* path inside the archive, '/'-separated */
  const char *srcpath; /* file on disk */
} ZipInput;

/* Write a stored-only ZIP from files (deterministic: sorted by arcname,
 * fixed DOS timestamps). */
int zip_pack(const ZipInput *files, int nfiles, const char *out_path,
             char *err, size_t errsz);

/* Path safety (exposed for tests): 1 when arcname is extractable safely. */
int zip_path_safe(const char *name);

#endif
