#define _POSIX_C_SOURCE 200809L /* fork/exec/mkstemp/dprintf under -std=c11 */
#include "http.h"
#include "common.h"
#include "fs.h"

#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <sys/stat.h>

#include "portable.h"

#ifdef _WIN32
#include <process.h>
#define por_getpid() _getpid()
#else
#define por_getpid() getpid()
#endif

static long http_max(const HttpOpts *o) {
  return (o && o->max_bytes > 0) ? o->max_bytes : HTTP_DEFAULT_MAX_BYTES;
}

static int http_timeout(const HttpOpts *o) {
  return (o && o->timeout_s > 0) ? o->timeout_s : HTTP_DEFAULT_TIMEOUT;
}

int http_is_local(const char *url) {
  if (!url || !*url) return 0;
  if (strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0)
    return 0;
  return 1; /* file:// or a plain path */
}

int http_curl_available(void) {
  static int cached = -1;
  if (cached >= 0) return cached;
#ifdef _WIN32
  cached = 1; /* curl.exe ships with Windows 10+; failures surface per fetch */
#else
  int pipefd[2];
  if (pipe(pipefd) != 0) { cached = 0; return 0; }
  pid_t pid = fork();
  if (pid < 0) { close(pipefd[0]); close(pipefd[1]); cached = 0; return 0; }
  if (pid == 0) {
    close(pipefd[0]);
    dup2(pipefd[1], 1);
    dup2(pipefd[1], 2);
    close(pipefd[1]);
    execlp("curl", "curl", "--version", (char *)NULL);
    _exit(127);
  }
  close(pipefd[1]);
  char buf[64];
  ssize_t n = read(pipefd[0], buf, sizeof buf - 1);
  close(pipefd[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  cached = (n > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
#endif
  return cached;
}

/* Copy a local file (path after file:// or a plain path) with limits. */
static int fetch_local(const char *path, const char *dest,
                       long max_bytes, char *err, size_t errsz) {
  long sz = fs_file_size(path);
  if (sz < 0) {
    if (err && errsz) snprintf(err, errsz, "cannot read '%s': %s",
                               path, strerror(errno));
    return -1;
  }
  if (sz > max_bytes) {
    if (err && errsz)
      snprintf(err, errsz, "'%s' is %ld bytes (limit %ld)", path, sz, max_bytes);
    return -1;
  }
  size_t len = 0;
  char *data = fs_read_file(path, &len);
  if (!data) {
    if (err && errsz) snprintf(err, errsz, "cannot read '%s'", path);
    return -1;
  }
  int rc = fs_write_file(dest, data, len);
  free(data);
  if (rc != 0 && err && errsz)
    snprintf(err, errsz, "cannot write '%s': %s", dest, strerror(errno));
  return rc;
}

const char *http_local_path(const char *url) {
  if (strncmp(url, "file://", 7) == 0) {
    const char *p = url + 7;
    if (strncmp(p, "localhost/", 10) == 0) p += 9; /* keep the slash */
    return p;
  }
  return url;
}

/* Run curl with an argv vector (never a shell). Captures stderr into err.
 * fail_http: pass --fail (registry downloads: 4xx/5xx is an error).
 * Requestors pass 0 so 4xx/5xx responses reach the caller with status. */
static int run_curl(char *const argv[], const HttpOpts *opts, int fail_http,
                    char *err, size_t errsz) {
  int timeout = http_timeout(opts);
  char tbuf[16];
  snprintf(tbuf, sizeof tbuf, "%d", timeout);
  char maxbuf[24];
  snprintf(maxbuf, sizeof maxbuf, "%ld", http_max(opts));

  /* assemble the curl argv once; both platforms spawn it directly
   * (never through a shell) */
  char *cargv[64];
  int c = 0;
  cargv[c++] = (char *)"curl";
  if (fail_http) cargv[c++] = (char *)"--fail";
  cargv[c++] = (char *)"--silent";
  cargv[c++] = (char *)"--show-error";
  cargv[c++] = (char *)"--location";
  cargv[c++] = (char *)"--globoff"; /* never glob {}[] in URLs */
  cargv[c++] = (char *)"--max-time";
  cargv[c++] = tbuf;
  cargv[c++] = (char *)"--connect-timeout";
  cargv[c++] = tbuf;
  cargv[c++] = (char *)"--max-filesize";
  cargv[c++] = maxbuf;
  for (int k = 0; argv[k]; k++) {
    if (c >= 62) {
      if (err && errsz) snprintf(err, errsz, "too many curl arguments");
      return -1;
    }
    cargv[c++] = argv[k];
  }
  cargv[c] = NULL;

#ifdef _WIN32
  /* Windows: no fork. _spawnvp runs the vector directly (no cmd.exe,
   * no metacharacter interpretation). stderr passes through to the
   * console; the exit code carries the outcome. */
  intptr_t r = _spawnvp(_P_WAIT, "curl", (const char *const *)cargv);
  if (r < 0) {
    if (err && errsz)
      snprintf(err, errsz, "curl is required for http(s) URLs but was not found in PATH");
    return -1;
  }
  if (r == 0) return 0;
  if (err && errsz) snprintf(err, errsz, "download failed (curl exit %d)", (int)r);
  return -1;
#else
  int errpipe[2];
  if (pipe(errpipe) != 0) {
    if (err && errsz) snprintf(err, errsz, "pipe: %s", strerror(errno));
    return -1;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(errpipe[0]);
    close(errpipe[1]);
    if (err && errsz) snprintf(err, errsz, "fork: %s", strerror(errno));
    return -1;
  }
  if (pid == 0) {
    close(errpipe[0]);
    dup2(errpipe[1], 2);
    close(errpipe[1]);
    execvp("curl", cargv);
    dprintf(errpipe[1], "curl not found in PATH\n");
    _exit(127);
  }
  close(errpipe[1]);
  char ebuf[512];
  size_t elen = 0;
  ssize_t n;
  while (elen < sizeof ebuf - 1 &&
         (n = read(errpipe[0], ebuf + elen, sizeof ebuf - 1 - elen)) > 0)
    elen += (size_t)n;
  close(errpipe[0]);
  ebuf[elen] = 0;
  int st = 0;
  waitpid(pid, &st, 0);
  int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
  if (code == 0) return 0;
  /* trim trailing newline */
  while (elen && (ebuf[elen - 1] == '\n' || ebuf[elen - 1] == '\r'))
    ebuf[--elen] = 0;
  if (err && errsz) {
    if (code == 127) snprintf(err, errsz, "curl is required for http(s) URLs but was not found in PATH");
    else if (elen) snprintf(err, errsz, "download failed (curl exit %d): %s", code, ebuf);
    else snprintf(err, errsz, "download failed (curl exit %d)", code);
  }
  return -1;
#endif
}

static char *tmp_sibling(const char *dest) {
  size_t n = strlen(dest);
  char *t = por_alloc(n + 32);
  snprintf(t, n + 32, "%s.part.%d", dest, (int)por_getpid());
  return t;
}

int http_fetch(const char *url, const char *dest_path,
               const HttpOpts *opts, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (!url || !*url) {
    if (err && errsz) snprintf(err, errsz, "empty URL");
    return -1;
  }
  if (!dest_path || !*dest_path) {
    if (err && errsz) snprintf(err, errsz, "no destination path");
    return -1;
  }
  long maxb = http_max(opts);

  /* Only http(s)/file (or a plain path) are fetchable; anything else
   * with a scheme prefix must fail loudly, never be read as a path. */
  if (strstr(url, "://") != NULL && strncmp(url, "http://", 7) != 0 &&
      strncmp(url, "https://", 8) != 0 && strncmp(url, "file://", 7) != 0) {
    if (err && errsz)
      snprintf(err, errsz, "unsupported URL scheme in '%.60s' "
                           "(allowed: http://, https://, file://)", url);
    return -1;
  }

  char *parent = fs_dirname(dest_path);
  if (fs_mkdir_p(parent) != 0) {
    if (err && errsz) snprintf(err, errsz, "cannot create '%s'", parent);
    free(parent);
    return -1;
  }
  free(parent);

  char *tmp = tmp_sibling(dest_path);
  fs_remove_file(tmp); /* stale leftover from a crash */

  int rc;
  if (http_is_local(url)) {
    rc = fetch_local(http_local_path(url), tmp, maxb, err, errsz);
  } else {
    if (!http_curl_available()) {
      if (err && errsz)
        snprintf(err, errsz,
                 "http(s) registry requires curl in PATH "
                 "(or use a file:// / local-path registry)");
      free(tmp);
      return -1;
    }
    char *cargv[8];
    cargv[0] = (char *)"-o";
    cargv[1] = tmp;
    cargv[2] = (char *)"--";
    cargv[3] = (char *)url;
    cargv[4] = NULL;
    rc = run_curl(cargv, opts, 1, err, errsz);
    if (rc == 0) {
      long sz = fs_file_size(tmp);
      if (sz < 0 || sz > maxb) {
        if (err && errsz)
          snprintf(err, errsz, "download exceeds size limit (%ld bytes, max %ld)",
                   sz, maxb);
        rc = -1;
      }
    }
  }

  if (rc != 0) {
    fs_remove_file(tmp);
    free(tmp);
    return -1;
  }
  if (fs_rename(tmp, dest_path) != 0) {
    if (err && errsz) snprintf(err, errsz, "cannot move download into place");
    fs_remove_file(tmp);
    free(tmp);
    return -1;
  }
  free(tmp);
  return 0;
}

int http_fetch_mem(const char *url, uint8_t **out, size_t *out_len,
                   const HttpOpts *opts, char *err, size_t errsz) {
  /* candidate roots, in order; the first that can actually create a file
   * wins (MSYS2 may export a POSIX TMPDIR the native CRT cannot use) */
  const char *roots[5];
  int nroots = 0;
  const char *e;
  if ((e = getenv("TMPDIR")) && *e) roots[nroots++] = e;
  if ((e = getenv("TEMP")) && *e) roots[nroots++] = e;
  if ((e = getenv("TMP")) && *e) roots[nroots++] = e;
  roots[nroots++] = ".";
  roots[nroots++] = "/tmp";
  /* portable replacement for mkstemp: C11 exclusive create ("x"), retried
   * on collision. The file is handed to http_fetch, which overwrites it. */
  static unsigned dl_seq;
  char tmpl[512];
  FILE *tf = NULL;
  for (int r = 0; r < nroots && !tf; r++) {
    for (int t = 0; t < 100 && !tf; t++) {
      snprintf(tmpl, sizeof tmpl, "%s/pooria-dl-%d-%u", roots[r],
               (int)por_getpid(), dl_seq++);
      tf = fopen(tmpl, "wbx");
      if (!tf && errno != EEXIST) break; /* root unusable -> next root */
    }
  }
  if (!tf) {
    if (err && errsz) snprintf(err, errsz, "cannot create temp file");
    return -1;
  }
  fclose(tf);
  int rc = http_fetch(url, tmpl, opts, err, errsz);
  if (rc != 0) {
    fs_remove_file(tmpl);
    return -1;
  }
  size_t len = 0;
  char *data = fs_read_file(tmpl, &len);
  fs_remove_file(tmpl);
  if (!data) {
    if (err && errsz) snprintf(err, errsz, "cannot read downloaded data");
    return -1;
  }
  if ((long)len > http_max(opts)) {
    free(data);
    if (err && errsz) snprintf(err, errsz, "download exceeds size limit");
    return -1;
  }
  *out = (uint8_t *)data;
  if (out_len) *out_len = len;
  return 0;
}

/* ---- general HTTP request (Net/HTTP modules, spec 12.9) --------------- */

static char *mk_req_tmp(const char *tag) {
  const char *dir = getenv("TMPDIR");
#ifdef _WIN32
  if (!dir || !*dir) dir = getenv("TEMP");
  if (!dir || !*dir) dir = getenv("TMP");
#endif
  if (!dir || !*dir) dir = ".";
  size_t n = strlen(dir) + 64;
  char *p = por_alloc(n);
  snprintf(p, n, "%s/pooria-%s-%d-XXXXXX", dir, tag, (int)por_getpid());
  int fd = mkstemp(p);
  if (fd < 0) {
    free(p);
    return NULL;
  }
  close(fd);
  return p;
}

/* Split the final response's header block: status code + raw headers. */
static int split_final_headers(const char *hdrs, int *status, char **rest) {
  const char *last = NULL;
  const char *p = hdrs;
  while ((p = strstr(p, "HTTP/")) != NULL) {
    if (p == hdrs || p[-1] == '\n') last = p;
    p += 5;
  }
  if (!last) return -1;
  const char *sp = strchr(last, ' ');
  if (!sp) return -1;
  *status = atoi(sp + 1);
  const char *nl = strchr(last, '\n');
  *rest = por_strdup(nl ? nl + 1 : "");
  return 0;
}

int http_request_mem(const char *method, const char *url,
                     const char *const *headers, int nheaders,
                     const char *body, size_t body_len,
                     const HttpOpts *opts,
                     int *out_status, char **out_hdrs,
                     uint8_t **out, size_t *out_len,
                     char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (out_status) *out_status = 0;
  if (out_hdrs) *out_hdrs = NULL;
  if (out) *out = NULL;
  if (out_len) *out_len = 0;
  if (!url || !*url) {
    if (err && errsz) snprintf(err, errsz, "empty URL");
    return -1;
  }
  if (strstr(url, "://") != NULL && strncmp(url, "http://", 7) != 0 &&
      strncmp(url, "https://", 8) != 0 && strncmp(url, "file://", 7) != 0) {
    if (err && errsz)
      snprintf(err, errsz,
               "unsupported URL scheme in '%.60s' "
               "(allowed: http://, https://, file://)",
               url);
    return -1;
  }
  long maxb = http_max(opts);

  /* local target: read directly, report a synthetic 200 */
  if (http_is_local(url)) {
    char *rerr = NULL;
    size_t blen = 0;
    char *data = fs_read_file_max(http_local_path(url), (size_t)maxb,
                                  &blen, &rerr);
    if (!data) {
      if (err && errsz)
        snprintf(err, errsz, "cannot read '%.60s'%s%s",
                 http_local_path(url), rerr ? ": " : "", rerr ? rerr : "");
      free(rerr);
      return -1;
    }
    free(rerr);
    if (out_status) *out_status = 200;
    if (out_hdrs) *out_hdrs = por_strdup("");
    *out = (uint8_t *)data;
    if (out_len) *out_len = blen;
    return 0;
  }

  if (!http_curl_available()) {
    if (err && errsz)
      snprintf(err, errsz,
               "http(s) requires curl in PATH (or use a file:// URL)");
    return -1;
  }

  char *hdr_tmp = mk_req_tmp("http-h");
  char *body_tmp = NULL;
  char *data_tmp = NULL;
  char *atpath = NULL;
  char **hdrargs = NULL;
  if (!hdr_tmp) {
    if (err && errsz) snprintf(err, errsz, "cannot create temp file");
    return -1;
  }
  if (body && body_len > 0) {
    char *werr = NULL;
    body_tmp = mk_req_tmp("http-b");
    if (!body_tmp || fs_write_file_atomic(body_tmp, body, body_len, &werr) != 0) {
      if (err && errsz)
        snprintf(err, errsz, "cannot write request body%s%s",
                 werr ? ": " : "", werr ? werr : "");
      free(werr);
      free(hdr_tmp);
      free(body_tmp);
      return -1;
    }
    free(werr);
  }
  data_tmp = mk_req_tmp("http-r");
  if (!data_tmp) {
    if (err && errsz) snprintf(err, errsz, "cannot create temp file");
    free(hdr_tmp);
    free(body_tmp);
    return -1;
  }

  char *av[64];
  int c = 0;
  if (method && *method && strcmp(method, "GET") != 0) {
    av[c++] = (char *)"-X";
    av[c++] = (char *)method;
  }
  if (nheaders > 0) {
    hdrargs = por_alloc((size_t)nheaders * sizeof(char *));
    for (int i = 0; i < nheaders; i++) hdrargs[i] = NULL;
    for (int i = 0; i < nheaders && c < 50; i++) {
      if (!headers[2 * i] || !headers[2 * i + 1]) continue;
      size_t pn = strlen(headers[2 * i]) + strlen(headers[2 * i + 1]) + 4;
      char *pair = por_alloc(pn);
      snprintf(pair, pn, "%s: %s", headers[2 * i], headers[2 * i + 1]);
      hdrargs[i] = pair;
      av[c++] = (char *)"-H";
      av[c++] = pair;
    }
  }
  if (body_tmp) {
    atpath = por_alloc(strlen(body_tmp) + 2);
    atpath[0] = '@';
    strcpy(atpath + 1, body_tmp);
    av[c++] = (char *)"--data-binary";
    av[c++] = atpath;
  }
  av[c++] = (char *)"-D";
  av[c++] = hdr_tmp;
  av[c++] = (char *)"-o";
  av[c++] = data_tmp;
  av[c++] = (char *)"--";
  av[c++] = (char *)url;
  av[c] = NULL;

  int rc = run_curl(av, opts, 0, err, errsz);

  if (hdrargs) {
    for (int i = 0; i < nheaders; i++) free(hdrargs[i]);
    free(hdrargs);
  }

  if (rc == 0) {
    long sz = fs_file_size(data_tmp);
    if (sz < 0 || sz > maxb) {
      if (err && errsz)
        snprintf(err, errsz, "response exceeds size limit (%ld bytes, max %ld)",
                 sz, maxb);
      rc = -1;
    }
  }

  if (rc == 0) {
    size_t hlen = 0;
    char *hd = fs_read_file(hdr_tmp, &hlen);
    int status = 0;
    char *rest = NULL;
    if (!hd || split_final_headers(hd, &status, &rest) != 0) {
      if (err && errsz) snprintf(err, errsz, "malformed response headers");
      free(hd);
      rc = -1;
    } else {
      size_t blen = 0;
      char *bod = fs_read_file(data_tmp, &blen);
      if (!bod) {
        if (err && errsz) snprintf(err, errsz, "cannot read response body");
        free(rest);
        rc = -1;
      } else {
        if (out_status) *out_status = status;
        if (out_hdrs) *out_hdrs = rest;
        else free(rest);
        *out = (uint8_t *)bod;
        if (out_len) *out_len = blen;
      }
      free(hd);
    }
  }

  fs_remove_file(hdr_tmp);
  fs_remove_file(data_tmp);
  if (body_tmp) fs_remove_file(body_tmp);
  free(hdr_tmp);
  free(data_tmp);
  free(body_tmp);
  free(atpath);
  return rc;
}
