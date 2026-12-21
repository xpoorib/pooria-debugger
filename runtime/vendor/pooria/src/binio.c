/* fseeko/ftello/ftruncate/fileno are POSIX; under -std=c11 glibc
 * hides them without an explicit feature test macro. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "binio.h"
#include "portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

/* 64-bit seek/tell: MSVCRT long is 32-bit, so Windows uses the
 * explicit 64-bit entry points; POSIX uses fseeko/ftello (off_t is
 * 64-bit on every supported target). */
#ifdef _WIN32
#define bin_fseek(f, off, whence) _fseeki64(f, off, whence)
#define bin_ftell(f) _ftelli64(f)
#else
#define bin_fseek(f, off, whence) fseeko(f, off, whence)
#define bin_ftell(f) ftello(f)
#endif

typedef struct {
  FILE *f;
  int used;
  int can_read;
  int can_write;
} BinSlot;

static BinSlot g_slots[BIN_MAX_HANDLES];

static BinSlot *slot_of(int h) {
  if (h < 0 || h >= BIN_MAX_HANDLES) return NULL;
  BinSlot *s = &g_slots[h];
  if (!s->used || !s->f) return NULL;
  return s;
}

int bin_open(const char *path, const char *mode, char *err, size_t errsz) {
  if (!path || !mode) {
    if (err && errsz) snprintf(err, errsz, "invalid arguments");
    return -1;
  }
  const char *fm;
  int can_read = 0, can_write = 0;
  if (strcmp(mode, "read") == 0)       { fm = "rb";  can_read = 1; }
  else if (strcmp(mode, "write") == 0) { fm = "wb+"; can_read = can_write = 1; }
  else if (strcmp(mode, "append") == 0){ fm = "ab+"; can_read = can_write = 1; }
  else if (strcmp(mode, "update") == 0){ fm = "rb+"; can_read = can_write = 1; }
  else {
    if (err && errsz)
      snprintf(err, errsz, "unknown mode \"%s\" (want read|write|append|update)",
               mode);
    return -1;
  }

  /* update must not truncate a missing file's data model: rb+ fails on
   * a missing path, which is exactly the "update, must exist" contract;
   * write/append create as needed via their modes. */
  FILE *f = fopen(path, fm);
  if (!f && strcmp(mode, "update") == 0) {
    /* create-empty then reopen read/write without truncating later */
    f = fopen(path, "wb+");
    can_read = can_write = 1;
  }
  if (!f) {
    if (err && errsz)
      snprintf(err, errsz, "cannot open \"%s\": %s", path, strerror(errno));
    return -1;
  }

  for (int i = 0; i < BIN_MAX_HANDLES; i++) {
    if (!g_slots[i].used) {
      g_slots[i].f = f;
      g_slots[i].used = 1;
      g_slots[i].can_read = can_read;
      g_slots[i].can_write = can_write;
      return i;
    }
  }
  fclose(f);
  if (err && errsz)
    snprintf(err, errsz, "too many open binary handles (max %d)",
             BIN_MAX_HANDLES);
  return -1;
}

int bin_valid(int h, int need_read, int need_write) {
  BinSlot *s = slot_of(h);
  if (!s) return 0;
  if (need_read && !s->can_read) return 0;
  if (need_write && !s->can_write) return 0;
  return 1;
}

int bin_close(int h) {
  BinSlot *s = slot_of(h);
  if (!s) return -1;
  FILE *f = s->f;
  s->f = NULL;
  s->used = 0;
  s->can_read = s->can_write = 0;
  return fclose(f) == 0 ? 0 : -1;
}

int bin_size(int h, long long *out) {
  BinSlot *s = slot_of(h);
  if (!s || !out) return -1;
  if (fflush(s->f) != 0) return -1;
#ifdef _WIN32
  __int64 sz = _filelengthi64(_fileno(s->f));
  if (sz < 0) return -1;
  *out = (long long)sz;
  return 0;
#else
  struct stat st;
  if (fstat(fileno(s->f), &st) != 0) return -1;
  *out = (long long)st.st_size;
  return 0;
#endif
}

int bin_tell(int h, long long *out) {
  BinSlot *s = slot_of(h);
  if (!s || !out) return -1;
  long long p = (long long)bin_ftell(s->f);
  if (p < 0) return -1;
  *out = p;
  return 0;
}

int bin_seek(int h, long long off, int whence) {
  BinSlot *s = slot_of(h);
  if (!s) return -1;
  int w;
  switch (whence) {
    case BIN_SEEK_START:   w = SEEK_SET; break;
    case BIN_SEEK_CURRENT: w = SEEK_CUR; break;
    case BIN_SEEK_END:     w = SEEK_END; break;
    default: return -1;
  }
  if (whence == BIN_SEEK_START && off < 0) return -1;
  return bin_fseek(s->f, off, w) == 0 ? 0 : -1;
}

int bin_read(int h, unsigned char *buf, size_t n, long long *got) {
  BinSlot *s = slot_of(h);
  if (!s || !got || (!buf && n)) return -1;
  if (!s->can_read) return -1;
  if (n > (size_t)BIN_MAX_READ) return -1;
  size_t r = fread(buf, 1, n, s->f);
  if (ferror(s->f)) return -1;
  *got = (long long)r;
  return 0;
}

int bin_write(int h, const unsigned char *buf, size_t n, long long *wrote) {
  BinSlot *s = slot_of(h);
  if (!s || !wrote || (!buf && n)) return -1;
  if (!s->can_write) return -1;
  if (n > (size_t)BIN_MAX_WRITE) return -1;
  size_t w = fwrite(buf, 1, n, s->f);
  *wrote = (long long)w;
  if (w != n || ferror(s->f)) return -1;
  return 0;
}

/* read_at/write_at preserve the current position: the whole point is
 * random access without disturbing an in-progress sequential pass. */
static int restore_seek(BinSlot *s, long long saved) {
  return bin_fseek(s->f, saved, SEEK_SET) == 0 ? 0 : -1;
}

int bin_read_at(int h, long long off, unsigned char *buf, size_t n,
                long long *got) {
  BinSlot *s = slot_of(h);
  if (!s || !got || off < 0 || (!buf && n)) return -1;
  if (!s->can_read) return -1;
  if (n > (size_t)BIN_MAX_READ) return -1;
  long long saved = (long long)bin_ftell(s->f);
  if (saved < 0) return -1;
  if (bin_fseek(s->f, off, SEEK_SET) != 0) return -1;
  size_t r = fread(buf, 1, n, s->f);
  int err = ferror(s->f) ? -1 : 0;
  if (restore_seek(s, saved) != 0) err = -1;
  if (err) return -1;
  *got = (long long)r;
  return 0;
}

int bin_write_at(int h, long long off, const unsigned char *buf, size_t n,
                 long long *wrote) {
  BinSlot *s = slot_of(h);
  if (!s || !wrote || off < 0 || (!buf && n)) return -1;
  if (!s->can_write) return -1;
  if (n > (size_t)BIN_MAX_WRITE) return -1;
  long long saved = (long long)bin_ftell(s->f);
  if (saved < 0) return -1;
  if (bin_fseek(s->f, off, SEEK_SET) != 0) return -1;
  size_t w = fwrite(buf, 1, n, s->f);
  int err = (w != n || ferror(s->f)) ? -1 : 0;
  if (restore_seek(s, saved) != 0) err = -1;
  if (err) return -1;
  *wrote = (long long)w;
  return 0;
}

int bin_truncate(int h, long long size) {
  BinSlot *s = slot_of(h);
  if (!s || size < 0) return -1;
  if (!s->can_write) return -1;
  if (fflush(s->f) != 0) return -1;
#ifdef _WIN32
  if (_chsize(_fileno(s->f), size) != 0) return -1;
#else
  if (ftruncate(fileno(s->f), (off_t)size) != 0) return -1;
#endif
  /* keep the position legal after shrinking */
  long long pos = (long long)bin_ftell(s->f);
  if (pos > size && bin_fseek(s->f, size, SEEK_SET) != 0) return -1;
  return 0;
}

int bin_flush(int h) {
  BinSlot *s = slot_of(h);
  if (!s) return -1;
  return fflush(s->f) == 0 ? 0 : -1;
}

int bin_sync(int h) {
  BinSlot *s = slot_of(h);
  if (!s) return -1;
  if (fflush(s->f) != 0) return -1;
  if (fsync(fileno(s->f)) != 0) return -1;
  return 0;
}


/* ---- Base64 (RFC 4648) ----------------------------------------------- */

static const char B64_ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int bin_b64_encode(const unsigned char *buf, size_t n, char **out, size_t *outn) {
  if (!out || !outn || (!buf && n)) return -1;
  if (n > (size_t)BIN_B64_MAX_IN) return -1;
  size_t groups = (n + 2) / 3;
  size_t m = groups * 4; /* never overflows: n <= 48 MiB */
  char *o = (char *)malloc(m + 1);
  if (!o) return -1;
  size_t j = 0;
  for (size_t i = 0; i < n; i += 3) {
    unsigned v = (unsigned)buf[i] << 16;
    if (i + 1 < n) v |= (unsigned)buf[i + 1] << 8;
    if (i + 2 < n) v |= (unsigned)buf[i + 2];
    o[j++] = B64_ALPHABET[(v >> 18) & 63];
    o[j++] = B64_ALPHABET[(v >> 12) & 63];
    o[j++] = (i + 1 < n) ? B64_ALPHABET[(v >> 6) & 63] : '=';
    o[j++] = (i + 2 < n) ? B64_ALPHABET[v & 63] : '=';
  }
  o[j] = '\0';
  *out = o;
  *outn = j;
  return 0;
}

static int b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

int bin_b64_decode(const char *text, size_t n, unsigned char **out, size_t *outn,
                   char *err, size_t errsz) {
  if (!out || !outn || (!text && n)) return -1;
  #define B64_FAIL(msg) do { if (err && errsz) snprintf(err, errsz, "%s", msg); return -1; } while (0)
  if (n % 4 != 0) B64_FAIL("length must be a multiple of 4");
  if (n > (size_t)BIN_B64_MAX_IN + 4) B64_FAIL("input too large");
  if (n == 0) {
    unsigned char *o = (unsigned char *)malloc(1);
    if (!o) return -1;
    *out = o; *outn = 0;
    return 0;
  }
  size_t pad = 0;
  if (text[n - 1] == '=') pad++;
  if (n >= 2 && text[n - 2] == '=') pad++;
  for (size_t i = 0; i < n - pad; i++) {
    if (text[i] == '=') B64_FAIL("'=' only allowed at the end");
  }
  size_t m = n / 4 * 3 - pad;
  unsigned char *o = (unsigned char *)malloc(m ? m : 1);
  if (!o) return -1;
  size_t j = 0;
  for (size_t i = 0; i < n; i += 4) {
    int a = b64_val((unsigned char)text[i]);
    int b = b64_val((unsigned char)text[i + 1]);
    int c = (text[i + 2] == '=') ? 0 : b64_val((unsigned char)text[i + 2]);
    int d = (text[i + 3] == '=') ? 0 : b64_val((unsigned char)text[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0) {
      free(o);
      B64_FAIL("invalid base64 character");
    }
    /* canonical form: '=' implies the surviving bits are zero */
    if (text[i + 2] == '=' && (b & 15) != 0) {
      free(o);
      B64_FAIL("non-canonical trailing bits");
    }
    if (text[i + 3] == '=' && text[i + 2] != '=' && (c & 3) != 0) {
      free(o);
      B64_FAIL("non-canonical trailing bits");
    }
    unsigned v = ((unsigned)a << 18) | ((unsigned)b << 12) |
                 ((unsigned)c << 6) | (unsigned)d;
    if (j < m) o[j++] = (unsigned char)((v >> 16) & 0xFF);
    if (j < m) o[j++] = (unsigned char)((v >> 8) & 0xFF);
    if (j < m) o[j++] = (unsigned char)(v & 0xFF);
  }
  *out = o;
  *outn = j;
  return 0;
  #undef B64_FAIL
}

/* ---- CRC-32 (IEEE) ---------------------------------------------------- */

static uint32_t g_crc_table[256];
static int g_crc_ready = 0;

static void crc_init(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++)
      c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    g_crc_table[i] = c;
  }
  g_crc_ready = 1;
}

uint32_t bin_crc32(const unsigned char *buf, size_t n) {
  if (!g_crc_ready) crc_init();
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++)
    c = g_crc_table[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}
