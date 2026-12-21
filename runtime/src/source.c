#include "source.h"

Source *source_from_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  Buf b;
  buf_init(&b);
  char tmp[8192];
  size_t n;
  while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_write(&b, tmp, n);
  int bad = ferror(f);
  fclose(f);
  if (bad) { buf_free(&b); return NULL; }
  Source *s = por_calloc(1, sizeof *s);
  s->name = por_strdup(path);
  s->text = buf_take(&b);
  s->len = strlen(s->text);
  return s;
}

Source *source_from_string(const char *name, const char *text) {
  Source *s = por_calloc(1, sizeof *s);
  s->name = por_strdup(name);
  s->text = por_strdup(text);
  s->len = strlen(s->text);
  return s;
}

void source_free(Source *s) {
  if (!s) return;
  free((void *)s->name);
  free(s->text);
  free(s);
}

void source_locate(const Source *s, size_t off, int *line, int *col) {
  int ln = 1, cl = 1;
  if (off > s->len) off = s->len;
  for (size_t i = 0; i < off; i++) {
    if (s->text[i] == '\n') { ln++; cl = 1; }
    else if (s->text[i] == '\r') { /* count columns normally; \r\n handled by \n */ cl++; }
    else cl++;
  }
  *line = ln;
  *col = cl;
}
