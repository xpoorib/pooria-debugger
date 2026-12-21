#ifndef POR_NET_H
#define POR_NET_H
/* Blocking TCP primitives for the Net module (spec 12.9).
 *
 * Handles are small opaque Ints (the raw socket descriptor) and are
 * validated on every call; using a closed or foreign handle raises a
 * fault instead of touching unrelated descriptors. Timeouts are in
 * milliseconds; timeout_ms <= 0 waits indefinitely. Every function
 * returns -1 (recv: NULL) and fills *err (caller-owned buffer) on
 * failure; err may be NULL. */

#include <stddef.h>

int por_tcp_listen(const char *host, int port, int backlog,
                   char *err, size_t errsz);
int por_tcp_connect(const char *host, int port, int timeout_ms,
                    char *err, size_t errsz);
int por_tcp_accept(int handle, int timeout_ms, char *err, size_t errsz);
long por_tcp_send(int handle, const char *data, size_t len,
                  char *err, size_t errsz);
/* Returns a malloc'd buffer (len 0 = peer closed the connection) or NULL
 * on error/timeout. Caller frees. */
char *por_tcp_recv(int handle, size_t max, int timeout_ms, size_t *out_len,
                   char *err, size_t errsz);
int por_tcp_close(int handle, char *err, size_t errsz);
int por_tcp_set_timeout(int handle, int timeout_ms, char *err, size_t errsz);
int por_tcp_local_port(int handle, char *err, size_t errsz);

#endif
