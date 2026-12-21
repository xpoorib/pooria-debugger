#ifndef POR_DBG_WIRE_H
#define POR_DBG_WIRE_H
/* DAP wire helpers: a small streaming JSON writer and Content-Length
 * message framing on stdin/stdout.  Parsing incoming JSON is done with the
 * runtime's own json.c DOM parser. */

#include "common.h"

/* ---- JSON writer ------------------------------------------------------ */
#define JW_MAX_DEPTH 64

typedef struct {
  Buf b;
  int depth;
  unsigned char is_obj[JW_MAX_DEPTH];
  unsigned char first[JW_MAX_DEPTH];
  int after_key;
} JW;

void jw_init(JW *w);
void jw_free(JW *w);
const char *jw_data(JW *w); /* NUL-terminated buffer ("" when empty) */
size_t jw_len(JW *w);

void jw_begin_obj(JW *w);
void jw_end_obj(JW *w);
void jw_begin_arr(JW *w);
void jw_end_arr(JW *w);
void jw_key(JW *w, const char *k);
void jw_str(JW *w, const char *s); /* NULL -> null */
void jw_strn(JW *w, const char *s, int n);
void jw_int(JW *w, long long v);
void jw_uint(JW *w, unsigned long long v);
void jw_double(JW *w, double v);
void jw_bool(JW *w, int v);
void jw_null(JW *w);
void jw_raw(JW *w, const char *valid_json_value);
/* Convenience: key + scalar value. NULL string written as null. */
void jw_kv_str(JW *w, const char *k, const char *v);
void jw_kv_int(JW *w, const char *k, long long v);
void jw_kv_bool(JW *w, const char *k, int v);

/* ---- framing ---------------------------------------------------------- */
typedef struct {
  Buf in;
  size_t consumed;
  int eof;
} DapReader;

void dap_reader_init(DapReader *r);
void dap_reader_free(DapReader *r);

/* Read one framed message (Content-Length: N\r\n\r\n<body>).
 *   timeout_ms < 0 : block until a message arrives or EOF
 *   timeout_ms == 0 : poll only
 * Returns 1 with a malloc'd body in *out_body, 0 on timeout, -1 on EOF or
 * a malformed header. */
int dap_reader_next(DapReader *r, int timeout_ms, char **out_body);

/* Write a framed message to stdout and flush. Returns 0 on success. */
int dap_write_frame(const char *json);
/* Write raw bytes to stdout (CLI / diagnostics). */
void dbg_write_out(const char *s, size_t n);

/* Poll stdin for readability without reading (timeout_ms < 0 blocks). */
int dbg_stdin_ready(int timeout_ms);

/* Base64 encode (used for instructionBytes in disassemble responses). */
char *dbg_base64(const unsigned char *data, size_t len);

/* Escape a string as a JSON string literal into a malloc'd buffer. */
char *dbg_json_quote(const char *s);

#endif
