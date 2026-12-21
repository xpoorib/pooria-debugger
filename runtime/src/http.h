#ifndef POR_HTTP_H
#define POR_HTTP_H
/* Fetching registry metadata and package artifacts.
 *
 * - file:// URLs and plain local paths are read directly (no network, used
 *   by the mock registry in tests);
 * - http(s):// uses the system `curl` binary via fork+exec (no shell, so
 *   URLs can never inject commands) with timeouts and size limits.
 * No credentials are ever placed on a command line or in a log. */

#include <stddef.h>
#include <stdint.h>

typedef struct {
  int timeout_s;   /* <=0 = default (30) */
  long max_bytes;  /* <=0 = default (64 MiB) */
} HttpOpts;

#define HTTP_DEFAULT_TIMEOUT 30
#define HTTP_DEFAULT_MAX_BYTES (64L * 1024L * 1024L)

/* 1 when the URL is handled without curl (file:// or a local path). */
int http_is_local(const char *url);

/* Map file:// URLs to a filesystem path (other URLs returned unchanged). */
const char *http_local_path(const char *url);

/* 1 when curl is usable for http(s) URLs. */
int http_curl_available(void);

/* Fetch url into dest_path (created via a private temp file, then renamed).
 * Returns 0 on success; err explains failures (HTTP status, timeout,
 * oversized, missing file). */
int http_fetch(const char *url, const char *dest_path,
               const HttpOpts *opts, char *err, size_t errsz);

/* Fetch into memory. Caller frees *out. */
int http_fetch_mem(const char *url, uint8_t **out, size_t *out_len,
                   const HttpOpts *opts, char *err, size_t errsz);

/* Perform an HTTP request and read the response into memory.
 * - method: "GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", ... (NULL = GET)
 * - headers: nheaders name/value pairs (either may be NULL to skip)
 * - body: request body (body_len may be 0; NULL = no body)
 * - out_status: HTTP status code (file:// and local paths report 200)
 * - out_hdrs: malloc'd raw header block of the FINAL response (may be
 *   "" ), caller frees
 * - out/out_len: response body, caller frees
 * Only http://, https:// and file:// (or a plain local path) are
 * accepted; any other scheme fails with an explicit error instead of
 * being treated as a filesystem path. http(s) uses the system curl
 * (same dependency and no-shell argv execution as http_fetch).
 * Returns 0 on success (even for 4xx/5xx - read out_status). */
int http_request_mem(const char *method, const char *url,
                     const char *const *headers, int nheaders,
                     const char *body, size_t body_len,
                     const HttpOpts *opts,
                     int *out_status, char **out_hdrs,
                     uint8_t **out, size_t *out_len,
                     char *err, size_t errsz);

#endif
