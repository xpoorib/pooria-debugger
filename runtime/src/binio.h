/* Binary file I/O core: bounded random-access handles over stdio.
 *
 * Handles are small integers (like sockets) validated on every call;
 * a closed or never-opened handle faults in the native layer instead
 * of touching freed memory. All reads and writes are explicitly
 * bounded (BIN_MAX_READ / BIN_MAX_WRITE) so no API can be asked for
 * an unbounded buffer.
 */
#ifndef POR_BINIO_H
#define POR_BINIO_H

#include <stddef.h>
#include <stdint.h>

#define BIN_MAX_HANDLES 64
#define BIN_MAX_READ    (4 * 1024 * 1024)   /* 4 MiB per read call  */
#define BIN_MAX_WRITE   (64 * 1024 * 1024)  /* 64 MiB per write call */

/* whence values for bin_seek */
#define BIN_SEEK_START   0
#define BIN_SEEK_CURRENT 1
#define BIN_SEEK_END     2

/* Open path in binary mode. mode: "read" | "write" | "append" | "update".
 * Returns a handle >= 0, or -1 with a message copied into err. */
int bin_open(const char *path, const char *mode, char *err, size_t errsz);

/* All of these return 0 on success, -1 on an invalid/closed handle or
 * I/O failure (caller reports via the native layer). */
int bin_close(int h);
int bin_size(int h, long long *out);
int bin_tell(int h, long long *out);
int bin_seek(int h, long long off, int whence);
int bin_read(int h, unsigned char *buf, size_t n, long long *got);
int bin_write(int h, const unsigned char *buf, size_t n, long long *wrote);
int bin_read_at(int h, long long off, unsigned char *buf, size_t n,
                long long *got);
int bin_write_at(int h, long long off, const unsigned char *buf, size_t n,
                 long long *wrote);
int bin_truncate(int h, long long size);
int bin_flush(int h); /* stdio buffer -> OS */
int bin_sync(int h);  /* stdio buffer -> OS -> disk (durable) */
int bin_valid(int h, int need_read, int need_write);

/* CRC-32 (IEEE 802.3, reflected, poly 0xEDB88320), init/xorout standard.
 * Known vector: crc32("123456789") == 0xCBF43926. */
uint32_t bin_crc32(const unsigned char *buf, size_t n);

/* RFC 4648 Base64. encode: malloc'd NUL-terminated output (caller
 * frees), input capped at BIN_B64_MAX_IN. decode: strict (length % 4,
 * alphabet, padding placement, canonical trailing bits); on error
 * returns -1 with a message in err. */
#define BIN_B64_MAX_IN (48 * 1024 * 1024)
int bin_b64_encode(const unsigned char *buf, size_t n, char **out, size_t *outn);
int bin_b64_decode(const char *text, size_t n, unsigned char **out, size_t *outn,
                   char *err, size_t errsz);

#endif /* POR_BINIO_H */
