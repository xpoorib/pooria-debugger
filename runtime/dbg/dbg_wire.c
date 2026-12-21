#define _POSIX_C_SOURCE 200809L
#include "dbg_wire.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#include <windows.h>
#define DBG_READ _read
#define DBG_WRITE _write
#else
#include <poll.h>
#include <unistd.h>
#define DBG_READ read
#define DBG_WRITE write
#endif

/* ================= JSON writer ========================================= */

void jw_init(JW *w) {
  memset(w, 0, sizeof *w);
  buf_init(&w->b);
}
void jw_free(JW *w) { buf_free(&w->b); }
const char *jw_data(JW *w) { return w->b.data ? w->b.data : ""; }
size_t jw_len(JW *w) { return w->b.len; }

static void jw_sep(JW *w) {
  if (w->depth <= 0) return;
  int d = w->depth - 1;
  if (!w->first[d]) buf_putc(&w->b, ',');
  w->first[d] = 0;
}

static void jw_pre(JW *w) {
  if (w->after_key) {
    w->after_key = 0;
    return;
  }
  jw_sep(w);
}

static void jw_escape_into(Buf *b, const char *s, int n) {
  buf_putc(b, '"');
  for (int i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    switch (c) {
      case '"': buf_puts(b, "\\\""); break;
      case '\\': buf_puts(b, "\\\\"); break;
      case '\b': buf_puts(b, "\\b"); break;
      case '\f': buf_puts(b, "\\f"); break;
      case '\n': buf_puts(b, "\\n"); break;
      case '\r': buf_puts(b, "\\r"); break;
      case '\t': buf_puts(b, "\\t"); break;
      default:
        if (c < 0x20) buf_printf(b, "\\u%04x", c);
        else buf_putc(b, (char)c);
        break;
    }
  }
  buf_putc(b, '"');
}

void jw_strn(JW *w, const char *s, int n) {
  jw_pre(w);
  if (!s) {
    buf_puts(&w->b, "null");
    return;
  }
  jw_escape_into(&w->b, s, n);
}

void jw_str(JW *w, const char *s) {
  if (!s) {
    jw_pre(w);
    buf_puts(&w->b, "null");
    return;
  }
  jw_strn(w, s, (int)strlen(s));
}

void jw_int(JW *w, long long v) {
  jw_pre(w);
  buf_printf(&w->b, "%lld", v);
}
void jw_uint(JW *w, unsigned long long v) {
  jw_pre(w);
  buf_printf(&w->b, "%llu", v);
}
void jw_double(JW *w, double v) {
  jw_pre(w);
  if (v != v || v > 1e308 || v < -1e308) {
    /* NaN/Inf are not valid JSON numbers: emit null */
    buf_puts(&w->b, "null");
    return;
  }
  if (v == (double)(long long)v && v < 1e15 && v > -1e15)
    buf_printf(&w->b, "%lld", (long long)v);
  else
    buf_printf(&w->b, "%.17g", v);
}
void jw_bool(JW *w, int v) {
  jw_pre(w);
  buf_puts(&w->b, v ? "true" : "false");
}
void jw_null(JW *w) {
  jw_pre(w);
  buf_puts(&w->b, "null");
}
void jw_raw(JW *w, const char *raw) {
  jw_pre(w);
  buf_puts(&w->b, raw ? raw : "null");
}

static void jw_push(JW *w, int is_obj) {
  if (w->depth < JW_MAX_DEPTH) {
    w->is_obj[w->depth] = (unsigned char)is_obj;
    w->first[w->depth] = 1;
  }
  w->depth++;
}

void jw_begin_obj(JW *w) {
  jw_pre(w);
  buf_putc(&w->b, '{');
  jw_push(w, 1);
}
void jw_end_obj(JW *w) {
  buf_putc(&w->b, '}');
  if (w->depth > 0) w->depth--;
}
void jw_begin_arr(JW *w) {
  jw_pre(w);
  buf_putc(&w->b, '[');
  jw_push(w, 0);
}
void jw_end_arr(JW *w) {
  buf_putc(&w->b, ']');
  if (w->depth > 0) w->depth--;
}

void jw_key(JW *w, const char *k) {
  jw_sep(w);
  Buf tmp;
  buf_init(&tmp);
  jw_escape_into(&tmp, k ? k : "", (int)strlen(k ? k : ""));
  buf_write(&w->b, tmp.data ? tmp.data : "", tmp.len);
  buf_free(&tmp);
  buf_putc(&w->b, ':');
  w->after_key = 1;
}

void jw_kv_str(JW *w, const char *k, const char *v) {
  jw_key(w, k);
  jw_str(w, v);
}
void jw_kv_int(JW *w, const char *k, long long v) {
  jw_key(w, k);
  jw_int(w, v);
}
void jw_kv_bool(JW *w, const char *k, int v) {
  jw_key(w, k);
  jw_bool(w, v);
}

char *dbg_json_quote(const char *s) {
  Buf b;
  buf_init(&b);
  jw_escape_into(&b, s ? s : "", (int)strlen(s ? s : ""));
  return buf_take(&b);
}

char *dbg_base64(const unsigned char *data, size_t len) {
  static const char *T =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t outn = ((len + 2) / 3) * 4;
  char *out = por_alloc(outn + 1);
  size_t o = 0;
  for (size_t i = 0; i < len; i += 3) {
    unsigned v = (unsigned)data[i] << 16;
    if (i + 1 < len) v |= (unsigned)data[i + 1] << 8;
    if (i + 2 < len) v |= (unsigned)data[i + 2];
    out[o++] = T[(v >> 18) & 63];
    out[o++] = T[(v >> 12) & 63];
    out[o++] = (i + 1 < len) ? T[(v >> 6) & 63] : '=';
    out[o++] = (i + 2 < len) ? T[v & 63] : '=';
  }
  out[o] = 0;
  return out;
}

/* ================= stdin/stdout ======================================== */

int dbg_stdin_ready(int timeout_ms) {
#ifdef _WIN32
  HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
  if (h == INVALID_HANDLE_VALUE || h == NULL) return 0;
  DWORD type = GetFileType(h);
  if (type == FILE_TYPE_PIPE) {
    DWORD avail = 0;
    if (PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) return avail > 0;
    return 0;
  }
  DWORD w = WaitForSingleObject(h, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
  return w == WAIT_OBJECT_0;
#else
  struct pollfd pfd;
  pfd.fd = 0;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int r = poll(&pfd, 1, timeout_ms);
  if (r > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) return 1;
  return 0;
#endif
}

void dbg_write_out(const char *s, size_t n) {
  size_t off = 0;
  while (off < n) {
#ifdef _WIN32
    int w = DBG_WRITE(1, s + off, (unsigned)((n - off) > 1u << 30 ? 1u << 30 : (n - off)));
#else
    ssize_t w = DBG_WRITE(1, s + off, n - off);
#endif
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      break;
    }
    off += (size_t)w;
  }
}

int dap_write_frame(const char *json) {
  size_t n = strlen(json);
  char hdr[64];
  int h = snprintf(hdr, sizeof hdr, "Content-Length: %zu\r\n\r\n", n);
  dbg_write_out(hdr, (size_t)h);
  dbg_write_out(json, n);
  return 0;
}

void dap_reader_init(DapReader *r) {
  memset(r, 0, sizeof *r);
  buf_init(&r->in);
}
void dap_reader_free(DapReader *r) {
  buf_free(&r->in);
  memset(r, 0, sizeof *r);
}

static void reader_compact(DapReader *r) {
  if (r->consumed == 0) return;
  size_t rem = r->in.len - r->consumed;
  if (rem > 0) memmove(r->in.data, r->in.data + r->consumed, rem);
  r->in.len = rem;
  if (r->in.data) r->in.data[rem] = 0;
  r->consumed = 0;
}

/* find header terminator; returns offset of the body start or 0 */
static size_t find_header_end(const char *s, size_t len, size_t *hdr_len) {
  for (size_t i = 0; i + 3 < len; i++) {
    if (s[i] == '\r' && s[i + 1] == '\n' && s[i + 2] == '\r' && s[i + 3] == '\n') {
      *hdr_len = i;
      return i + 4;
    }
    if (s[i] == '\n' && s[i + 1] == '\n') {
      *hdr_len = i;
      return i + 2;
    }
  }
  return 0;
}

static long parse_content_length(const char *hdr, size_t len) {
  long cl = -1;
  size_t i = 0;
  while (i < len) {
    size_t line_end = i;
    while (line_end < len && hdr[line_end] != '\n') line_end++;
    size_t l = line_end - i;
    if (l > 0 && hdr[i + l - 1] == '\r') l--;
    if (l > 15 && strncasecmp(hdr + i, "Content-Length:", 15) == 0) {
      const char *p = hdr + i + 15;
      const char *e = hdr + i + l;
      while (p < e && (*p == ' ' || *p == '\t')) p++;
      long v = 0;
      int digits = 0;
      while (p < e && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (v > 512L * 1024 * 1024) return -1;
        p++;
        digits++;
      }
      if (digits > 0) cl = v;
    }
    i = line_end + 1;
  }
  return cl;
}

static int reader_fill(DapReader *r, int timeout_ms) {
  if (dbg_stdin_ready(timeout_ms) == 0) return 0;
  char tmp[4096];
  int n = DBG_READ(0, tmp, (unsigned)sizeof tmp);
  if (n == 0) {
    r->eof = 1;
    return -1;
  }
  if (n < 0) {
#ifdef _WIN32
    return -1;
#else
    if (errno == EINTR || errno == EAGAIN) return 0;
    r->eof = 1;
    return -1;
#endif
  }
  buf_write(&r->in, tmp, (size_t)n);
  return 1;
}

int dap_reader_next(DapReader *r, int timeout_ms, char **out_body) {
  *out_body = NULL;
  reader_compact(r);
  for (;;) {
    if (r->in.len > 0) {
      size_t hdr_len = 0;
      size_t body_off = find_header_end(r->in.data ? r->in.data : "", r->in.len, &hdr_len);
      if (body_off) {
        long cl = parse_content_length(r->in.data, hdr_len);
        if (cl < 0) {
          /* malformed header: drop what we have to avoid a stuck reader */
          r->in.len = 0;
          return -1;
        }
        if (r->in.len >= body_off + (size_t)cl) {
          char *body = por_alloc((size_t)cl + 1);
          memcpy(body, r->in.data + body_off, (size_t)cl);
          body[cl] = 0;
          r->consumed = body_off + (size_t)cl;
          *out_body = body;
          return 1;
        }
      }
    }
    if (r->eof) return -1;
    int f = reader_fill(r, timeout_ms);
    if (f < 0) {
      if (r->eof && r->in.len == 0) return -1;
      if (r->eof) return -1;
    }
    if (f == 0) {
      if (timeout_ms == 0) return 0;
      if (timeout_ms > 0) return 0;
      /* blocking: keep waiting */
      if (r->eof) return -1;
    }
  }
}
