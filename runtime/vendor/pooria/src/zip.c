#include "zip.h"
#include "common.h"
#include "fs.h"

#include <stdio.h>

#define SIG_LOCAL  0x04034b50u
#define SIG_CENTRAL 0x02014b50u
#define SIG_EOCD   0x06054b50u

static uint32_t ru32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}
static uint16_t ru16(const uint8_t *p) {
  return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}
static void wu32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wu16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void zerr(char *err, size_t errsz, const char *msg) {
  if (err && errsz) snprintf(err, errsz, "%s", msg);
}

/* ---- path safety ------------------------------------------------------- */

int zip_path_safe(const char *name) {
  if (!name || !*name) return 0;
  size_t n = strlen(name);
  if (n >= ZIP_MAX_NAME) return 0;
  if (name[0] == '/' || name[0] == '\\') return 0;
  /* windows drive / UNC */
  if (n >= 2 && name[1] == ':') return 0;
  if (n >= 2 && name[0] == '\\' && name[1] == '\\') return 0;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)name[i];
    if (c < 0x20 || c == 0x7f) return 0; /* control chars incl. NUL */
    if (c == '\\') return 0;             /* require '/' separators */
  }
  /* component rules: no "", ".", ".." components ("" = leading/repeated /) */
  const char *s = name;
  size_t len = n;
  int ends_slash = (name[len - 1] == '/');
  if (ends_slash) len--; /* directory entry: trailing slash is the marker */
  if (len == 0) return 0;
  const char *end = name + len;
  while (s < end) {
    const char *e = s;
    while (e < end && *e != '/') e++;
    size_t cl = (size_t)(e - s);
    if (cl == 0) return 0;                 /* leading or double slash */
    if (cl == 1 && s[0] == '.') return 0;  /* "." component */
    if (cl == 2 && s[0] == '.' && s[1] == '.') return 0; /* ".." */
    if (cl > 255) return 0;
    s = e + 1;
  }
  return 1;
}

/* ---- central directory index ------------------------------------------- */

typedef struct {
  const char *name;   /* points into data */
  uint16_t namelen;
  uint16_t flags;
  uint16_t method;
  uint32_t crc, csize, usize;
  uint32_t local_off;
  uint32_t ext_attr;
  uint16_t ver_made;
} ZEntry;

typedef struct {
  ZEntry *items;
  int n;
} ZIndex;

static int zindex_build(const uint8_t *data, size_t len, ZIndex *ix,
                        char *err, size_t errsz) {
  ix->items = NULL;
  ix->n = 0;
  if (len < 22) { zerr(err, errsz, "archive too small"); return -1; }
  /* find EOCD scanning backwards (comment up to 65535) */
  size_t scan = len < 22u + 65535u ? len : 22u + 65535u;
  size_t eocd = (size_t)-1;
  for (size_t i = len - 22; ; i--) {
    if (ru32(data + i) == SIG_EOCD) { eocd = i; break; }
    if (i == 0 || len - i > scan) break;
  }
  if (eocd == (size_t)-1) { zerr(err, errsz, "not a ZIP archive (no end record)"); return -1; }
  uint16_t disk = ru16(data + eocd + 4);
  uint16_t cd_disk = ru16(data + eocd + 6);
  uint16_t entries = ru16(data + eocd + 10);
  uint32_t cd_size = ru32(data + eocd + 12);
  uint32_t cd_off = ru32(data + eocd + 16);
  if (disk != 0 || cd_disk != 0) { zerr(err, errsz, "multi-disk ZIP not supported"); return -1; }
  if (entries > ZIP_MAX_ENTRIES) {
    if (err && errsz) snprintf(err, errsz, "too many entries (%u, max %d)",
                               entries, ZIP_MAX_ENTRIES);
    return -1;
  }
  if ((size_t)cd_off + cd_size > eocd) {
    zerr(err, errsz, "corrupt central directory bounds");
    return -1;
  }
  ix->items = por_calloc(entries ? entries : 1, sizeof(ZEntry));
  size_t p = cd_off;
  for (int i = 0; i < (int)entries; i++) {
    if (p + 46 > eocd || ru32(data + p) != SIG_CENTRAL) {
      zerr(err, errsz, "corrupt central directory entry");
      goto fail;
    }
    ZEntry *e = &ix->items[i];
    e->ver_made = ru16(data + p + 4);
    e->flags = ru16(data + p + 8);
    e->method = ru16(data + p + 10);
    e->crc = ru32(data + p + 16);
    e->csize = ru32(data + p + 20);
    e->usize = ru32(data + p + 24);
    e->namelen = ru16(data + p + 28);
    uint16_t extralen = ru16(data + p + 30);
    uint16_t commentlen = ru16(data + p + 32);
    e->ext_attr = ru32(data + p + 38);
    e->local_off = ru32(data + p + 42);
    if (p + 46 + e->namelen + extralen + commentlen > eocd) {
      zerr(err, errsz, "central directory entry overruns archive");
      goto fail;
    }
    e->name = (const char *)(data + p + 46);
    p += 46u + e->namelen + extralen + commentlen;
    ix->n++;
  }
  return 0;
fail:
  free(ix->items);
  ix->items = NULL;
  ix->n = 0;
  return -1;
}

/* Validate one entry's metadata + path; fills data offset when data_out. */
static int entry_check(const ZEntry *e, const uint8_t *data, size_t len,
                       const char **name_z, size_t *data_off,
                       char *err, size_t errsz) {
  if (e->namelen == 0 || e->namelen >= ZIP_MAX_NAME) {
    zerr(err, errsz, "entry with bad name length");
    return -1;
  }
  char name[ZIP_MAX_NAME + 1];
  memcpy(name, e->name, e->namelen);
  name[e->namelen] = 0;
  if (memchr(e->name, 0, e->namelen)) {
    zerr(err, errsz, "entry name contains NUL byte");
    return -1;
  }
  if (!zip_path_safe(name)) {
    if (err && errsz) snprintf(err, errsz, "unsafe entry path '%s'", name);
    return -1;
  }
  if (e->flags & 1u) {
    if (err && errsz) snprintf(err, errsz, "encrypted entry '%s' rejected", name);
    return -1;
  }
  if (e->method != 0) {
    if (err && errsz)
      snprintf(err, errsz,
               "unsupported compression method %u for '%s' "
               "(v1 supports stored entries only; repack with zip -0)",
               e->method, name);
    return -1;
  }
  if (e->csize != e->usize) {
    if (err && errsz) snprintf(err, errsz, "stored entry '%s' has size mismatch", name);
    return -1;
  }
  if (e->usize > ZIP_MAX_FILE) {
    if (err && errsz) snprintf(err, errsz, "entry '%s' exceeds size limit", name);
    return -1;
  }
  /* symlink detection (only meaningful when a UNIX creator is declared) */
  if ((e->ver_made >> 8) != 0) {
    uint32_t fmt = e->ext_attr >> 16;
    if ((fmt & 0170000u) == 0120000u) {
      if (err && errsz) snprintf(err, errsz, "symlink entry '%s' rejected", name);
      return -1;
    }
  }
  if (data_off) {
    if ((size_t)e->local_off + 30 > len) {
      zerr(err, errsz, "local header out of bounds");
      return -1;
    }
    const uint8_t *lh = data + e->local_off;
    if (ru32(lh) != SIG_LOCAL) {
      zerr(err, errsz, "bad local header signature");
      return -1;
    }
    uint16_t lnamelen = ru16(lh + 26);
    uint16_t lextralen = ru16(lh + 28);
    size_t off = (size_t)e->local_off + 30u + lnamelen + lextralen;
    if (off + e->csize > len) {
      zerr(err, errsz, "entry data out of bounds");
      return -1;
    }
    /* the local name must match the central name (no swap attacks) */
    if (lnamelen != e->namelen ||
        memcmp(lh + 30, e->name, e->namelen) != 0) {
      zerr(err, errsz, "local/central entry name mismatch");
      return -1;
    }
    *data_off = off;
  }
  if (name_z) *name_z = e->name; /* not NUL-terminated; caller copies */
  return 0;
}

static int index_find(const ZIndex *ix, const char *name, size_t nlen) {
  for (int i = 0; i < ix->n; i++)
    if (ix->items[i].namelen == nlen &&
        memcmp(ix->items[i].name, name, nlen) == 0)
      return i;
  return -1;
}

/* ---- public read APIs -------------------------------------------------- */

int zip_read_entry(const uint8_t *data, size_t len, const char *name,
                   uint8_t **out, size_t *out_len, char *err, size_t errsz) {
  ZIndex ix;
  if (zindex_build(data, len, &ix, err, errsz) != 0) return -1;
  int i = index_find(&ix, name, strlen(name));
  if (i < 0) {
    if (err && errsz) snprintf(err, errsz, "entry '%s' not found in archive", name);
    free(ix.items);
    return -1;
  }
  ZEntry *e = &ix.items[i];
  size_t data_off = 0;
  int rc = entry_check(e, data, len, NULL, &data_off, err, errsz);
  if (rc != 0) { free(ix.items); return -1; }
  uint8_t *buf = por_alloc(e->usize + 1);
  memcpy(buf, data + data_off, e->usize);
  buf[e->usize] = 0;
  if (por_crc32(buf, e->usize) != e->crc) {
    if (err && errsz) snprintf(err, errsz, "CRC mismatch for '%s'", name);
    free(buf);
    free(ix.items);
    return -1;
  }
  size_t usize = e->usize;
  free(ix.items);
  *out = buf;
  if (out_len) *out_len = usize;
  return 0;
}

int zip_has_entry(const uint8_t *data, size_t len, const char *name) {
  ZIndex ix;
  if (zindex_build(data, len, &ix, NULL, 0) != 0) return 0;
  int hit = index_find(&ix, name, strlen(name)) >= 0;
  free(ix.items);
  return hit;
}

int zip_extract(const uint8_t *data, size_t len, const char *dest_dir,
                char *err, size_t errsz) {
  ZIndex ix;
  if (zindex_build(data, len, &ix, err, errsz) != 0) return -1;
  if (fs_mkdir_p(dest_dir) != 0) {
    zerr(err, errsz, "cannot create destination directory");
    free(ix.items);
    return -1;
  }
  uint64_t total = 0;
  char **seen = por_calloc(ix.n ? (size_t)ix.n : 1, sizeof(char *));
  int nseen = 0;
  int rc = -1;

  for (int i = 0; i < ix.n; i++) {
    ZEntry *e = &ix.items[i];
    size_t data_off = 0;
    if (entry_check(e, data, len, NULL, &data_off, err, errsz) != 0) goto done;
    char name[ZIP_MAX_NAME + 1];
    memcpy(name, e->name, e->namelen);
    name[e->namelen] = 0;

    /* duplicates could shadow earlier files */
    for (int k = 0; k < nseen; k++)
      if (strcmp(seen[k], name) == 0) {
        if (err && errsz) snprintf(err, errsz, "duplicate entry '%s'", name);
        goto done;
      }
    seen[nseen] = por_strdup(name);
    nseen++;

    total += e->usize;
    if (total > ZIP_MAX_TOTAL) {
      zerr(err, errsz, "archive exceeds total uncompressed size limit");
      goto done;
    }

    int is_dir = (e->namelen > 0 && e->name[e->namelen - 1] == '/');
    char *full = fs_join(dest_dir, name);
    if (is_dir) {
      if (fs_mkdir_p(full) != 0) {
        if (err && errsz) snprintf(err, errsz, "cannot create directory '%s'", name);
        free(full);
        goto done;
      }
      free(full);
      continue;
    }
    /* parent directory */
    char *parent = fs_dirname(full);
    if (fs_mkdir_p(parent) != 0) {
      if (err && errsz) snprintf(err, errsz, "cannot create parent of '%s'", name);
      free(parent);
      free(full);
      goto done;
    }
    free(parent);

    uint8_t *buf = por_alloc(e->usize ? e->usize : 1);
    memcpy(buf, data + data_off, e->usize);
    if (por_crc32(buf, e->usize) != e->crc) {
      if (err && errsz) snprintf(err, errsz, "CRC mismatch for '%s'", name);
      free(buf);
      free(full);
      goto done;
    }
    /* 0644: never executable — package code must not gain exec hooks */
    if (fs_write_file(full, buf, e->usize) != 0) {
      if (err && errsz) snprintf(err, errsz, "cannot write '%s'", name);
      free(buf);
      free(full);
      goto done;
    }
    free(buf);
    free(full);
  }
  rc = 0;
done:
  for (int k = 0; k < nseen; k++) free(seen[k]);
  free(seen);
  free(ix.items);
  return rc;
}

/* ---- pack -------------------------------------------------------------- */

static int cmp_zipinput(const void *a, const void *b) {
  const ZipInput *x = a, *y = b;
  return strcmp(x->arcname, y->arcname);
}

int zip_pack(const ZipInput *files, int nfiles, const char *out_path,
             char *err, size_t errsz) {
  if (nfiles <= 0) { zerr(err, errsz, "nothing to pack"); return -1; }
  if (nfiles > ZIP_MAX_ENTRIES) { zerr(err, errsz, "too many files"); return -1; }
  ZipInput *sorted = por_alloc(sizeof(ZipInput) * (size_t)nfiles);
  memcpy(sorted, files, sizeof(ZipInput) * (size_t)nfiles);
  qsort(sorted, (size_t)nfiles, sizeof(ZipInput), cmp_zipinput);

  Buf out;
  buf_init(&out);
  typedef struct { uint32_t off, crc, size; uint16_t namelen; } CD;
  CD *cd = por_calloc((size_t)nfiles, sizeof(CD));
  uint64_t total = 0;
  int rc = -1;

  for (int i = 0; i < nfiles; i++) {
    const ZipInput *f = &sorted[i];
    if (!zip_path_safe(f->arcname) ||
        f->arcname[strlen(f->arcname) - 1] == '/') {
      if (err && errsz) snprintf(err, errsz, "unsafe archive name '%s'", f->arcname);
      goto done;
    }
    if (strlen(f->arcname) >= ZIP_MAX_NAME) {
      if (err && errsz) snprintf(err, errsz, "archive name too long");
      goto done;
    }
    size_t flen = 0;
    char *fdata = fs_read_file(f->srcpath, &flen);
    if (!fdata) {
      if (err && errsz) snprintf(err, errsz, "cannot read '%s'", f->srcpath);
      goto done;
    }
    if (flen > ZIP_MAX_FILE) {
      if (err && errsz) snprintf(err, errsz, "'%s' exceeds size limit", f->srcpath);
      free(fdata);
      goto done;
    }
    total += flen;
    if (total > ZIP_MAX_TOTAL) {
      if (err && errsz) snprintf(err, errsz, "package exceeds size limit");
      free(fdata);
      goto done;
    }
    uint16_t nl = (uint16_t)strlen(f->arcname);

    cd[i].off = (uint32_t)out.len;
    cd[i].crc = por_crc32((const uint8_t *)fdata, flen);
    cd[i].size = (uint32_t)flen;
    cd[i].namelen = nl;

    /* local header (30 bytes) + name + data — fixed 1980-01-01 timestamp */
    uint8_t lh[30];
    memset(lh, 0, sizeof lh);
    wu32(lh + 0, SIG_LOCAL);
    wu16(lh + 4, 20);          /* version needed */
    wu16(lh + 6, 0);           /* flags */
    wu16(lh + 8, 0);           /* method: stored */
    wu16(lh + 10, 0);          /* time 00:00:00 */
    wu16(lh + 12, 0x21);       /* date 1980-01-01 (deterministic) */
    wu32(lh + 14, cd[i].crc);
    wu32(lh + 18, cd[i].size);
    wu32(lh + 22, cd[i].size);
    wu16(lh + 26, nl);
    wu16(lh + 28, 0);
    buf_write(&out, (const char *)lh, 30);
    buf_write(&out, f->arcname, nl);
    buf_write(&out, fdata, flen);
    free(fdata);
  }

  uint32_t cd_start = (uint32_t)out.len;
  for (int i = 0; i < nfiles; i++) {
    uint8_t ch[46];
    memset(ch, 0, sizeof ch);
    wu32(ch + 0, SIG_CENTRAL);
    wu16(ch + 4, 20);          /* version made by: DOS 2.0 (no unix attrs) */
    wu16(ch + 6, 20);
    wu16(ch + 8, 0);           /* flags */
    wu16(ch + 10, 0);          /* stored */
    wu16(ch + 12, 0);          /* time */
    wu16(ch + 14, 0x21);       /* date */
    wu32(ch + 16, cd[i].crc);
    wu32(ch + 20, cd[i].size);
    wu32(ch + 24, cd[i].size);
    wu16(ch + 28, cd[i].namelen);
    wu32(ch + 42, cd[i].off);
    buf_write(&out, (const char *)ch, 46);
    buf_write(&out, sorted[i].arcname, cd[i].namelen);
  }
  uint32_t cd_size = (uint32_t)out.len - cd_start;
  uint8_t eo[22];
  memset(eo, 0, sizeof eo);
  wu32(eo + 0, SIG_EOCD);
  wu16(eo + 8, (uint16_t)nfiles);
  wu16(eo + 10, (uint16_t)nfiles);
  wu32(eo + 12, cd_size);
  wu32(eo + 16, cd_start);
  buf_write(&out, (const char *)eo, 22);

  if (fs_write_file(out_path, out.data, out.len) != 0) {
    if (err && errsz) snprintf(err, errsz, "cannot write '%s'", out_path);
    goto done;
  }
  rc = 0;
done:
  free(cd);
  free(sorted);
  buf_free(&out);
  return rc;
}
