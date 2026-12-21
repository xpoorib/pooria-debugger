#define _POSIX_C_SOURCE 200809L /* mkdir/lstat/opendir under -std=c11 */
#include "fs.h"
#include "common.h"

#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <share.h>
#include <fcntl.h>
#endif

#include "portable.h"

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#endif

int fs_exists(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0;
}

int fs_is_dir(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int fs_is_file(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

long fs_file_size(const char *path) {
  struct stat st;
  if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
  return (long)st.st_size;
}

int fs_mkdir_p(const char *path) {
  if (!path || !*path) return -1;
  char *tmp = por_strdup(path);
  size_t n = strlen(tmp);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = 0;
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return -1; }
      *p = '/';
    }
  }
  int rc = 0;
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) rc = -1;
  free(tmp);
  return rc;
}

char *fs_join(const char *a, const char *b) {
  if (!a || !*a) return por_strdup(b ? b : "");
  if (!b || !*b) return por_strdup(a);
  size_t na = strlen(a), nb = strlen(b);
  int need_slash = (a[na - 1] != '/');
  char *out = por_alloc(na + nb + 2);
  memcpy(out, a, na);
  if (need_slash) out[na++] = '/';
  memcpy(out + na, b, nb + 1);
  return out;
}

char *fs_dirname(const char *path) {
  if (!path || !*path) return por_strdup(".");
  const char *slash = strrchr(path, '/');
  if (!slash) return por_strdup(".");
  if (slash == path) return por_strdup("/");
  return por_strndup(path, (size_t)(slash - path));
}

char *fs_basename(const char *path) {
  if (!path || !*path) return por_strdup("");
  const char *slash = strrchr(path, '/');
  return por_strdup(slash ? slash + 1 : path);
}

char *fs_read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return NULL; }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
  char *buf = por_alloc((size_t)sz + 1);
  if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    fclose(f);
    free(buf);
    return NULL;
  }
  fclose(f);
  buf[sz] = 0;
  if (out_len) *out_len = (size_t)sz;
  return buf;
}

int fs_write_file(const char *path, const void *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  int rc = 0;
  if (len && fwrite(data, 1, len, f) != len) rc = -1;
  if (fclose(f) != 0) rc = -1;
  return rc;
}

int fs_is_symlink(const char *path) {
  struct stat st;
  return path && lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

char *fs_read_file_max(const char *path, size_t max, size_t *out_len,
                       char **err) {
  if (err) *err = NULL;
  if (out_len) *out_len = 0;
  FILE *f = path && *path ? fopen(path, "rb") : NULL;
  if (!f) {
    if (err) *err = por_strdup("cannot open file");
    return NULL;
  }
  struct stat st;
  if (fstat(fileno(f), &st) != 0) {
    fclose(f);
    if (err) *err = por_strdup("cannot stat file");
    return NULL;
  }
  if (!S_ISREG(st.st_mode)) {
    fclose(f);
    if (err) *err = por_strdup("not a regular file");
    return NULL;
  }
  if (st.st_size < 0 ||
      (unsigned long long)st.st_size > (unsigned long long)max) {
    fclose(f);
    if (err) {
      char m[192];
      snprintf(m, sizeof m, "file too large (%llu bytes, limit %llu)",
               (unsigned long long)st.st_size, (unsigned long long)max);
      *err = por_strdup(m);
    }
    return NULL;
  }
  size_t sz = (size_t)st.st_size;
  char *buf = por_alloc(sz + 1);
  if (sz > 0 && fread(buf, 1, sz, f) != sz) {
    fclose(f);
    free(buf);
    if (err) *err = por_strdup("read error");
    return NULL;
  }
  if (fclose(f) != 0) {
    free(buf);
    if (err) *err = por_strdup("read error");
    return NULL;
  }
  buf[sz] = 0;
  if (out_len) *out_len = sz;
  return buf;
}

int fs_write_file_atomic(const char *path, const void *data, size_t len,
                         char **err) {
  if (err) *err = NULL;
  if (!path || !*path) {
    if (err) *err = por_strdup("empty path");
    return -1;
  }
  size_t n = strlen(path);
  char *tmpl = por_alloc(n + 8);
  memcpy(tmpl, path, n);
  memcpy(tmpl + n, ".XXXXXX", 8); /* mkstemp template in the same dir */
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    if (err) *err = por_strdup(strerror(errno));
    free(tmpl);
    return -1;
  }
  struct stat st;
  if (stat(path, &st) == 0) (void)fchmod(fd, st.st_mode & 0777);
  const char *p = (const char *)data;
  size_t left = len;
  while (left > 0) {
    ssize_t w = write(fd, p, left);
    if (w < 0) {
      if (errno == EINTR) continue;
      goto fail;
    }
    p += w;
    left -= (size_t)w;
  }
  if (fsync(fd) != 0) goto fail;
  if (close(fd) != 0) {
    fd = -1; /* closed even when close() reports an error */
    goto fail;
  }
  fd = -1;
  if (rename(tmpl, path) != 0) {
    /* some platforms refuse to rename over an existing file */
    if (errno != EEXIST || unlink(path) != 0 || rename(tmpl, path) != 0)
      goto fail;
  }
  free(tmpl);
  return 0;

fail: {
  int e = errno;
  if (fd >= 0) close(fd);
  unlink(tmpl);
  if (err) *err = por_strdup(strerror(e));
  free(tmpl);
  return -1;
}
}

int fs_rename(const char *from, const char *to) {
  return rename(from, to) == 0 ? 0 : -1;
}

int fs_remove_file(const char *path) {
  return unlink(path) == 0 ? 0 : -1;
}

int fs_rm_rf(const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) return fs_exists(path) ? -1 : 0; /* already gone */
  if (S_ISLNK(st.st_mode) || S_ISREG(st.st_mode)) return fs_remove_file(path);
  if (!S_ISDIR(st.st_mode)) return -1;
  DIR *d = opendir(path);
  if (!d) return -1;
  struct dirent *e;
  int rc = 0;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    char *child = fs_join(path, e->d_name);
    if (fs_rm_rf(child) != 0) rc = -1;
    free(child);
  }
  closedir(d);
  if (rmdir(path) != 0) rc = -1;
  return rc;
}

int fs_find_root(const char *from_dir, const char *marker, char **out_root) {
  char *dir = por_strdup(from_dir && *from_dir ? from_dir : ".");
  for (int depth = 0; depth < 64; depth++) {
    char *m = fs_join(dir, marker);
    int hit = fs_is_file(m);
    free(m);
    if (hit) { *out_root = dir; return 0; }
    char *parent = fs_dirname(dir);
    if (strcmp(parent, dir) == 0) { free(parent); break; }
    free(dir);
    dir = parent;
  }
  free(dir);
  return -1;
}

char *fs_pooria_home(void) {
  const char *env = getenv("POORIA_HOME");
  if (env && *env) return por_strdup(env);
  const char *home = getenv("HOME");
  if (!home || !*home) home = getenv("USERPROFILE");
  if (!home || !*home) home = ".";
  return fs_join(home, ".pooria");
}


/* ---- expansion (spec 12.5) ------------------------------------------- */

static const char *fs_tmp_dir(void) {
  const char *d = getenv("TMPDIR");
#ifdef _WIN32
  if (!d || !*d) d = getenv("TEMP");
  if (!d || !*d) d = getenv("TMP");
#endif
  if (!d || !*d) {
#ifdef _WIN32
    d = ".";
#else
    /* prefer the system temp dir; fall back to the working directory
     * (fs_temp_dir absolutizes the result either way) */
    d = access("/tmp", W_OK) == 0 ? "/tmp" : ".";
#endif
  }
  return d;
}

int fs_copy(const char *from, const char *to, char **err) {
  if (err) *err = NULL;
  if (!from || !*from || !to || !*to) {
    if (err) *err = por_strdup("empty path");
    return -1;
  }
  struct stat st;
  if (stat(from, &st) != 0) {
    if (err) *err = por_strdup(strerror(errno));
    return -1;
  }
  if (S_ISDIR(st.st_mode)) {
    if (err) *err = por_strdup("cannot copy a directory");
    return -1;
  }
  FILE *in = fopen(from, "rb");
  if (!in) {
    if (err) *err = por_strdup(strerror(errno));
    return -1;
  }
  size_t tn = strlen(to);
  char *tmpl = por_alloc(tn + 16);
  snprintf(tmpl, tn + 16, "%s.XXXXXX", to);
  int tfd = mkstemp(tmpl);
  if (tfd < 0) {
    if (err) *err = por_strdup(strerror(errno));
    free(tmpl);
    fclose(in);
    return -1;
  }
  FILE *out = fdopen(tfd, "wb");
  if (!out) {
    if (err) *err = por_strdup(strerror(errno));
    close(tfd);
    unlink(tmpl);
    free(tmpl);
    fclose(in);
    return -1;
  }
  int rc = 0;
  char buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) {
      if (err) *err = por_strdup(strerror(errno));
      rc = -1;
      break;
    }
  }
  if (rc == 0 && ferror(in)) {
    if (err) *err = por_strdup(strerror(errno));
    rc = -1;
  }
  fclose(in);
  if (fclose(out) != 0 && rc == 0) {
    if (err) *err = por_strdup(strerror(errno));
    rc = -1;
  }
  if (rc == 0 && rename(tmpl, to) != 0) {
    if (err) *err = por_strdup(strerror(errno));
    rc = -1;
  }
  if (rc != 0) unlink(tmpl);
  free(tmpl);
  return rc;
}

int fs_rmdir(const char *path, char **err) {
  if (err) *err = NULL;
  if (!path || !*path) {
    if (err) *err = por_strdup("empty path");
    return -1;
  }
  if (rmdir(path) != 0) {
    if (err) *err = por_strdup(strerror(errno));
    return -1;
  }
  return 0;
}

char *fs_normalize(const char *path) {
  if (!path) return NULL;
  size_t len = strlen(path);
  char *work = por_alloc(len + 2);
#ifdef _WIN32
  for (size_t i = 0; i < len; i++)
    work[i] = (path[i] == '\\') ? '/' : path[i];
  work[len] = 0; /* por_alloc is malloc: the loop copied no NUL */
#else
  memcpy(work, path, len + 1);
#endif
  if (len == 0) {
    work[0] = '.';
    work[1] = 0;
    return work;
  }

  size_t i = 0;
  int root = 0;
  char drive[4] = "";
  if (((work[0] >= 'A' && work[0] <= 'Z') ||
       (work[0] >= 'a' && work[0] <= 'z')) &&
      work[1] == ':') {
    drive[0] = work[0];
    drive[1] = ':';
    i = 2;
  }
  if (work[i] == '/') {
    root = 1;
    while (work[i] == '/') i++;
  }

  /* component stack (offsets into a scratch buffer) */
  char *scratch = por_alloc(len + 2);
  size_t sc = 0;
  char **comps = NULL;
  size_t *offs = NULL, *lens = NULL;
  size_t nc = 0, cap = 0;
  while (work[i]) {
    size_t start = i;
    while (work[i] && work[i] != '/') i++;
    size_t l = i - start;
    while (work[i] == '/') i++;
    if (l == 0) continue;
    if (l == 1 && work[start] == '.') continue;
    if (l == 2 && work[start] == '.' && work[start + 1] == '.') {
      if (nc > 0 && !(lens[nc - 1] == 2 &&
                      scratch[offs[nc - 1]] == '.' &&
                      scratch[offs[nc - 1] + 1] == '.')) {
        nc--; /* pop the previous component */
      } else if (!root) {
        /* keep leading ".." for relative paths */
        goto push;
      }
      continue;
    }
  push:
    if (nc == cap) {
      cap = cap ? cap * 2 : 16;
      comps = por_realloc(comps, cap * sizeof(char *));
      offs = por_realloc(offs, cap * sizeof(size_t));
      lens = por_realloc(lens, cap * sizeof(size_t));
    }
    memcpy(scratch + sc, work + start, l);
    offs[nc] = sc;
    lens[nc] = l;
    nc++;
    sc += l;
    scratch[sc++] = '/';
  }

  /* assemble: drive + root + components */
  size_t outn = strlen(drive) + (root ? 1 : 0);
  for (size_t k = 0; k < nc; k++) outn += lens[k] + 1;
  char *out = por_alloc(outn + 2);
  size_t o = 0;
  strcpy(out + o, drive);
  o += strlen(drive);
  if (root) out[o++] = '/';
  if (nc == 0) {
    if (!root && drive[0] == 0) {
      out[o++] = '.';
    }
  } else {
    for (size_t k = 0; k < nc; k++) {
      if (k > 0) out[o++] = '/';
      memcpy(out + o, scratch + offs[k], lens[k]);
      o += lens[k];
    }
  }
  out[o] = 0;
  free(comps);
  free(offs);
  free(lens);
  free(scratch);
  free(work);
  return out;
}

char *fs_temp_file(void) {
  const char *dir = fs_tmp_dir();
  size_t n = strlen(dir) + 32;
  char *p = por_alloc(n);
  snprintf(p, n, "%s/pooria-XXXXXX", dir);
  int fd = mkstemp(p);
  if (fd < 0) {
    free(p);
    return NULL;
  }
  close(fd);
  return p;
}

/* A temp directory path must be absolute: a relative fallback (e.g.
 * TMPDIR=".") would otherwise scatter directories into whatever
 * directory the process happens to run in. */
static int fs_path_is_abs(const char *p) {
  if (!p || !*p) return 0;
  if (p[0] == '/') return 1;
#ifdef _WIN32
  if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
      p[1] == ':')
    return 1;
#endif
  return 0;
}

char *fs_temp_dir(void) {
  const char *dir = fs_tmp_dir();
  char *base = NULL;
  if (!fs_path_is_abs(dir)) {
    char *cwd = fs_cwd();
    if (!cwd) return NULL;
    size_t cl = strlen(cwd), dl = strlen(dir);
    base = por_alloc(cl + dl + 2);
    if (!base) { free(cwd); return NULL; }
    snprintf(base, cl + dl + 2, "%s/%s", cwd, dir);
    free(cwd);
    dir = base;
  }
  static unsigned seq;
  for (int t = 0; t < 100; t++) {
    size_t n = strlen(dir) + 48;
    char *p = por_alloc(n);
    snprintf(p, n, "%s/pooria-tmp-%d-%u", dir, (int)getpid(), seq++);
    if (mkdir(p, 0700) == 0) {
      free(base);
      return p;
    }
    free(p);
  }
  free(base);
  return NULL;
}

char *fs_cwd(void) {
  size_t cap = 4096;
  char *buf = por_alloc(cap);
  for (;;) {
    if (getcwd(buf, cap)) return buf;
    if (errno != ERANGE) {
      free(buf);
      return NULL;
    }
    cap *= 2;
    buf = por_realloc(buf, cap);
  }
}

long long fs_mtime(const char *path) {
  struct stat st;
  if (!path || stat(path, &st) != 0) return -1;
  return (long long)st.st_mtime;
}

/* ---- advisory file locks (spec 12.5) ---------------------------------
 * Exclusive locks on a lock file, held in a per-process table (64
 * slots) so the API behaves identically on both platforms:
 *   - POSIX: fcntl(F_SETLK) write lock (per-process semantics; the
 *     separate lock file means closing unrelated fds cannot drop it).
 *   - Windows: LockFileEx exclusive (conflicts even intra-process,
 *     which the table idempotency already prevents).
 * timeout_ms is a single-try when 0; retry every 10 ms until it
 * expires. Lock files are never deleted on unlock (deleting a lock
 * file that another process holds is a classic race).
 * Caveat (documented): do not open/close lock files yourself while
 * a lock is held - POSIX releases fcntl locks when ANY fd to the
 * file is closed in this process. */

#define FS_LOCK_SLOTS 64

typedef struct {
  int fd;
  char *path;
} FsLockSlot;

static FsLockSlot g_locks[FS_LOCK_SLOTS];

static int fs_lock_try(int fd) {
#ifdef _WIN32
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  if (h == INVALID_HANDLE_VALUE) return -1;
  OVERLAPPED ov;
  memset(&ov, 0, sizeof ov);
  /* FAIL_IMMEDIATELY: without it LockFileEx blocks until the region
   * is free, defeating timeout_ms=0 (the try would wait out the
   * holder and report success instead of a conflict). */
  if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                 0, MAXDWORD, MAXDWORD, &ov))
    return 0;
  DWORD e = GetLastError();
  return (e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING) ? 1 : -1;
#else
  struct flock fl;
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_whence = SEEK_SET;
  fl.l_start = 0;
  fl.l_len = 0;
  if (fcntl(fd, F_SETLK, &fl) == 0) return 0;
  return (errno == EACCES || errno == EAGAIN) ? 1 : -1;
#endif
}

static void fs_lock_release(int fd) {
#ifdef _WIN32
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  if (h != INVALID_HANDLE_VALUE) {
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
  }
#else
  struct flock fl;
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_UNLCK;
  fl.l_whence = SEEK_SET;
  fcntl(fd, F_SETLK, &fl);
#endif
}

int fs_lock(const char *path, int timeout_ms) {
  if (!path || !*path || timeout_ms < 0) return -1;
  for (int i = 0; i < FS_LOCK_SLOTS; i++)
    if (g_locks[i].path && strcmp(g_locks[i].path, path) == 0) return 0; /* idempotent */
  int slot = -1;
  for (int i = 0; i < FS_LOCK_SLOTS; i++)
    if (!g_locks[i].path) { slot = i; break; }
  if (slot < 0) return -1; /* table full */
#ifdef _WIN32
  int fd = _open(path, _O_RDWR | _O_CREAT, _S_IREAD | _S_IWRITE);
#else
  int fd = open(path, O_RDWR | O_CREAT, 0600);
#endif
  if (fd < 0) return -1;
  int waited = 0;
  for (;;) {
    int r = fs_lock_try(fd);
    if (r == 0) break;
    if (r < 0 || waited >= timeout_ms) {
#ifdef _WIN32
      _close(fd);
#else
      close(fd);
#endif
      return -1;
    }
#ifdef _WIN32
    Sleep(10);
#else
    {
      struct timespec ts;
      ts.tv_sec = 0;
      ts.tv_nsec = 10 * 1000 * 1000;
      nanosleep(&ts, NULL);
    }
#endif
    waited += 10;
  }
  g_locks[slot].fd = fd;
  g_locks[slot].path = por_strdup(path);
  if (!g_locks[slot].path) {
    fs_lock_release(fd);
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
    return -1;
  }
  return 0;
}

int fs_unlock(const char *path) {
  if (!path || !*path) return -1;
  for (int i = 0; i < FS_LOCK_SLOTS; i++) {
    if (g_locks[i].path && strcmp(g_locks[i].path, path) == 0) {
      fs_lock_release(g_locks[i].fd);
#ifdef _WIN32
      _close(g_locks[i].fd);
#else
      close(g_locks[i].fd);
#endif
      free(g_locks[i].path);
      g_locks[i].path = NULL;
      g_locks[i].fd = -1;
      return 0;
    }
  }
  return -1;
}
