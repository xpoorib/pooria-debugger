#ifndef POR_SHA256_H
#define POR_SHA256_H
/* SHA-256 (FIPS 180-4) for package artifact verification. */

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t h[8];
  uint64_t total;      /* bytes fed so far */
  uint8_t buf[64];
  size_t buflen;
} Sha256Ctx;

void sha256_init(Sha256Ctx *c);
void sha256_update(Sha256Ctx *c, const void *data, size_t len);
void sha256_final(Sha256Ctx *c, char out[65]); /* lowercase hex, NUL-terminated */

void sha256_hex(const void *data, size_t len, char out[65]);
int sha256_file(const char *path, char out[65]); /* 0 on success */

#endif
