/* TCP sockets for the Net module (spec 12.9). POSIX + Windows (MSYS2).
 *
 * Design: blocking sockets with readiness waits via select() (portable
 * to winsock) and per-socket SO_RCVTIMEO/SO_SNDTIMEO. The handle IS
 * the descriptor: no global table, so the file has no shared mutable
 * state. A stale handle that no longer refers to a socket fails in the
 * OS call (EBADF / ENOTSOCK / WSAENOTSOCK) instead of corrupting
 * anything. POORIA itself is single-threaded; concurrent use only
 * happens in the C test suite, which always goes through OS
 * validation. */

#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include "common.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET por_sock;
#define POR_BAD_SOCK INVALID_SOCKET
#define por_sock_close closesocket
static int g_wsa_ready = 0;
static int net_init(void) {
  if (!g_wsa_ready) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
    g_wsa_ready = 1;
  }
  return 0;
}
static int sock_errno(void) { return WSAGetLastError(); }
static void set_err(char *err, size_t errsz, const char *what) {
  if (err && errsz)
    snprintf(err, errsz, "%s (winsock error %d)", what, sock_errno());
}
#else
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
typedef int por_sock;
#define POR_BAD_SOCK (-1)
#define por_sock_close close
static int net_init(void) { return 0; }
static void set_err(char *err, size_t errsz, const char *what) {
  if (err && errsz) snprintf(err, errsz, "%s: %s", what, strerror(errno));
}
#endif

/* Is `s` a live socket? Guards every path that would otherwise
 * FD_SET() a stale or foreign descriptor: on POSIX an out-of-range
 * descriptor overflows fd_set and corrupts the stack. */
static int sock_valid(por_sock s);
#ifdef _WIN32
static int sock_valid(por_sock s) {
  if (s == INVALID_SOCKET) return 0;
  int t = 0;
  int len = (int)sizeof t;
  return getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&t, &len) == 0;
}
#else
static int sock_valid(por_sock s) {
  struct stat st;
  return s >= 0 && fstat(s, &st) == 0 && S_ISSOCK(st.st_mode);
}
#endif

/* Wait until `s` is readable (readable=1) or writable (readable=0).
 * timeout_ms < 0 = infinite. Returns 1 ready, 0 timeout, -1 error. */
static int wait_ready(por_sock s, int readable, int timeout_ms) {
  if (!sock_valid(s)) return -1;
#ifndef _WIN32
  if ((int)s >= FD_SETSIZE) return -1; /* select cannot watch it */
#endif
  fd_set set;
  FD_ZERO(&set);
  FD_SET(s, &set);
  struct timeval tv;
  struct timeval *tvp = NULL;
  if (timeout_ms >= 0) {
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    tvp = &tv;
  }
  for (;;) {
    int r = select((int)s + 1, readable ? &set : NULL,
                   readable ? NULL : &set, NULL, tvp);
    if (r < 0) {
#ifdef _WIN32
      return -1;
#else
      if (errno == EINTR) continue;
      return -1;
#endif
    }
    return r;
  }
}

int por_tcp_listen(const char *host, int port, int backlog,
                   char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (net_init() != 0) {
    if (err && errsz) snprintf(err, errsz, "socket subsystem unavailable");
    return -1;
  }
  char portstr[16];
  snprintf(portstr, sizeof portstr, "%d", port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  struct addrinfo *res = NULL;
  int gai = getaddrinfo((host && *host) ? host : NULL, portstr, &hints, &res);
  if (gai != 0) {
    if (err && errsz)
      snprintf(err, errsz, "cannot resolve '%s': %s",
               (host && *host) ? host : "*", gai_strerror(gai));
    return -1;
  }
  int rc = -1;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    por_sock s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == POR_BAD_SOCK) continue;
    int one = 1;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one,
                     sizeof one);
    if (bind(s, ai->ai_addr, (int)ai->ai_addrlen) == 0 &&
        listen(s, backlog > 0 ? backlog : 16) == 0) {
      rc = (int)s;
      break;
    }
    por_sock_close(s);
  }
  if (rc < 0 && err && errsz) set_err(err, errsz, "bind/listen failed");
  freeaddrinfo(res);
  return rc;
}

int por_tcp_connect(const char *host, int port, int timeout_ms,
                    char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (!host || !*host) {
    if (err && errsz) snprintf(err, errsz, "empty host");
    return -1;
  }
  if (net_init() != 0) {
    if (err && errsz) snprintf(err, errsz, "socket subsystem unavailable");
    return -1;
  }
  char portstr[16];
  snprintf(portstr, sizeof portstr, "%d", port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = NULL;
  int gai = getaddrinfo(host, portstr, &hints, &res);
  if (gai != 0) {
    if (err && errsz)
      snprintf(err, errsz, "cannot resolve '%s': %s", host, gai_strerror(gai));
    return -1;
  }
  int rc = -1;
  for (struct addrinfo *ai = res; ai && rc < 0; ai = ai->ai_next) {
    por_sock s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == POR_BAD_SOCK) continue;
    /* non-blocking connect with a bounded wait */
#ifdef _WIN32
    u_long nb = 1;
    (void)ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif
    int cr = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
    if (cr != 0) {
      int inprogress;
#ifdef _WIN32
      inprogress = WSAGetLastError() == WSAEWOULDBLOCK;
#else
      inprogress = errno == EINPROGRESS || errno == EWOULDBLOCK;
#endif
      if (!inprogress) {
        por_sock_close(s);
        continue;
      }
      int w = wait_ready(s, 0, timeout_ms > 0 ? timeout_ms : -1);
      if (w <= 0) { /* timeout or select error */
        por_sock_close(s);
        continue;
      }
      int soerr = 0;
      socklen_t slen = sizeof soerr;
      if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen) != 0 ||
          soerr != 0) {
        por_sock_close(s);
        continue;
      }
    }
    /* success: restore blocking mode */
#ifdef _WIN32
    u_long bl = 0;
    (void)ioctlsocket(s, FIONBIO, &bl);
#else
    if (fl >= 0) (void)fcntl(s, F_SETFL, fl);
#endif
    rc = (int)s;
  }
  if (rc < 0 && err && errsz) {
    if (err[0] == 0) set_err(err, errsz, "connect failed");
  }
  freeaddrinfo(res);
  return rc;
}

int por_tcp_accept(int handle, int timeout_ms, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  por_sock s = (por_sock)handle;
  if (!sock_valid(s)) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  int w = wait_ready(s, 1, timeout_ms > 0 ? timeout_ms : -1);
  if (w < 0) {
    if (err && errsz) set_err(err, errsz, "accept wait failed");
    return -1;
  }
  if (w == 0) {
    if (err && errsz) snprintf(err, errsz, "timed out waiting for connection");
    return -1;
  }
  por_sock c = accept(s, NULL, NULL);
  if (c == POR_BAD_SOCK) {
    if (err && errsz) set_err(err, errsz, "accept failed");
    return -1;
  }
  return (int)c;
}

long por_tcp_send(int handle, const char *data, size_t len,
                  char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  por_sock s = (por_sock)handle;
  size_t done = 0;
  while (done < len) {
    long n = send(s, data + done, (int)(len - done), 0);
    if (n < 0) {
#ifdef _WIN32
      int e = WSAGetLastError();
      if (e == WSAEINTR) continue;
#else
      if (errno == EINTR) continue;
#endif
      if (err && errsz) set_err(err, errsz, "send failed");
      return -1;
    }
    if (n == 0) break;
    done += (size_t)n;
  }
  return (long)done;
}

char *por_tcp_recv(int handle, size_t max, int timeout_ms, size_t *out_len,
                   char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (out_len) *out_len = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return NULL;
  }
  if (max == 0) max = 1;
  por_sock s = (por_sock)handle;
  if (!sock_valid(s)) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return NULL;
  }
  int w = wait_ready(s, 1, timeout_ms > 0 ? timeout_ms : -1);
  if (w < 0) {
    if (err && errsz) set_err(err, errsz, "recv wait failed");
    return NULL;
  }
  if (w == 0) {
    if (err && errsz) snprintf(err, errsz, "timed out");
    return NULL;
  }
  char *buf = por_alloc(max + 1);
  for (;;) {
    long n = recv(s, buf, (int)max, 0);
    if (n < 0) {
#ifdef _WIN32
      int e = WSAGetLastError();
      if (e == WSAEINTR) continue;
#else
      if (errno == EINTR) continue;
#endif
      if (err && errsz) set_err(err, errsz, "recv failed");
      free(buf);
      return NULL;
    }
    if (out_len) *out_len = (size_t)n;
    buf[n] = 0;
    return buf; /* n == 0 means the peer closed (empty result) */
  }
}

int por_tcp_close(int handle, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  if (por_sock_close((por_sock)handle) != 0) {
    if (err && errsz) set_err(err, errsz, "close failed");
    return -1;
  }
  return 0;
}

int por_tcp_set_timeout(int handle, int timeout_ms, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  por_sock s = (por_sock)handle;
  if (timeout_ms < 0) timeout_ms = 0;
#ifdef _WIN32
  DWORD tv = (DWORD)timeout_ms;
  if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv,
                 sizeof tv) != 0 ||
      setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv,
                 sizeof tv) != 0) {
    if (err && errsz) set_err(err, errsz, "setsockopt failed");
    return -1;
  }
#else
  struct timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) != 0 ||
      setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) != 0) {
    if (err && errsz) set_err(err, errsz, "setsockopt failed");
    return -1;
  }
#endif
  return 0;
}

int por_tcp_local_port(int handle, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (handle <= 0) {
    if (err && errsz) snprintf(err, errsz, "invalid socket handle");
    return -1;
  }
  struct sockaddr_storage ss;
  socklen_t slen = sizeof ss;
  if (getsockname((por_sock)handle, (struct sockaddr *)&ss, &slen) != 0) {
    if (err && errsz) set_err(err, errsz, "getsockname failed");
    return -1;
  }
  if (ss.ss_family == AF_INET)
    return ntohs(((struct sockaddr_in *)&ss)->sin_port);
  if (ss.ss_family == AF_INET6)
    return ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
  if (err && errsz) snprintf(err, errsz, "unknown address family");
  return -1;
}
