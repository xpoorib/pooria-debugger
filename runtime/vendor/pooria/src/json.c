#include "json.h"
#include "common.h"

#include <math.h>
#include <stdio.h>

#define JSON_MAX_DEPTH 64

/* ---- constructors ------------------------------------------------------ */

Json *json_new(JsonKind kind) {
  Json *j = por_calloc(1, sizeof *j);
  j->kind = kind;
  return j;
}

Json *json_str(const char *s) {
  Json *j = json_new(JSON_STR);
  j->u.str = por_strdup(s ? s : "");
  return j;
}

Json *json_num(double n) {
  Json *j = json_new(JSON_NUM);
  j->u.num = n;
  return j;
}

Json *json_bool(int b) {
  Json *j = json_new(JSON_BOOL);
  j->u.b = !!b;
  return j;
}

Json *json_obj(void) { return json_new(JSON_OBJ); }
Json *json_arr(void) { return json_new(JSON_ARR); }

void json_free(Json *j) {
  if (!j) return;
  switch (j->kind) {
    case JSON_STR:
      free(j->u.str);
      break;
    case JSON_ARR:
      for (int i = 0; i < j->u.arr.len; i++) json_free(j->u.arr.items[i]);
      free(j->u.arr.items);
      break;
    case JSON_OBJ:
      for (int i = 0; i < j->u.obj.len; i++) {
        free(j->u.obj.keys[i]);
        json_free(j->u.obj.vals[i]);
      }
      free(j->u.obj.keys);
      free(j->u.obj.vals);
      break;
    default:
      break;
  }
  free(j);
}

Json *json_obj_get(const Json *o, const char *key) {
  if (!o || o->kind != JSON_OBJ || !key) return NULL;
  for (int i = 0; i < o->u.obj.len; i++)
    if (strcmp(o->u.obj.keys[i], key) == 0) return o->u.obj.vals[i];
  return NULL;
}

int json_obj_has(const Json *o, const char *key) {
  return json_obj_get(o, key) != NULL;
}

void json_obj_set(Json *o, const char *key, Json *v) {
  if (!o || o->kind != JSON_OBJ || !key || !v) { json_free(v); return; }
  for (int i = 0; i < o->u.obj.len; i++) {
    if (strcmp(o->u.obj.keys[i], key) == 0) {
      json_free(o->u.obj.vals[i]);
      o->u.obj.vals[i] = v;
      return;
    }
  }
  if (o->u.obj.len == o->u.obj.cap) {
    o->u.obj.cap = o->u.obj.cap ? o->u.obj.cap * 2 : 8;
    o->u.obj.keys = por_realloc(o->u.obj.keys, sizeof(char *) * (size_t)o->u.obj.cap);
    o->u.obj.vals = por_realloc(o->u.obj.vals, sizeof(Json *) * (size_t)o->u.obj.cap);
  }
  o->u.obj.keys[o->u.obj.len] = por_strdup(key);
  o->u.obj.vals[o->u.obj.len] = v;
  o->u.obj.len++;
}

void json_arr_push(Json *a, Json *v) {
  if (!a || a->kind != JSON_ARR || !v) { json_free(v); return; }
  if (a->u.arr.len == a->u.arr.cap) {
    a->u.arr.cap = a->u.arr.cap ? a->u.arr.cap * 2 : 8;
    a->u.arr.items = por_realloc(a->u.arr.items, sizeof(Json *) * (size_t)a->u.arr.cap);
  }
  a->u.arr.items[a->u.arr.len++] = v;
}

const char *json_get_str(const Json *j, const char *key, const char *def) {
  Json *v = json_obj_get(j, key);
  return (v && v->kind == JSON_STR) ? v->u.str : def;
}

double json_get_num(const Json *j, const char *key, double def) {
  Json *v = json_obj_get(j, key);
  return (v && v->kind == JSON_NUM) ? v->u.num : def;
}

int json_get_bool(const Json *j, const char *key, int def) {
  Json *v = json_obj_get(j, key);
  return (v && v->kind == JSON_BOOL) ? v->u.b : def;
}

/* ---- parser ------------------------------------------------------------ */

typedef struct {
  const char *base;   /* start of input (for error offsets) */
  const char *p, *end;
  char *err;
  size_t errsz;
  int failed;
} JParse;

static void jfail(JParse *J, const char *msg) {
  if (J->failed) return;
  J->failed = 1;
  if (J->err && J->errsz)
    snprintf(J->err, J->errsz, "%s (byte %zu)", msg, (size_t)(J->p - J->base));
}

static void jskip(JParse *J) {
  while (J->p < J->end &&
         (*J->p == ' ' || *J->p == '\t' || *J->p == '\n' || *J->p == '\r'))
    J->p++;
}

static Json *jvalue(JParse *J, int depth);

static int jutf8(JParse *J, unsigned cp, Buf *out) {
  if (cp < 0x80) {
    buf_putc(out, (char)cp);
  } else if (cp < 0x800) {
    buf_putc(out, (char)(0xC0 | (cp >> 6)));
    buf_putc(out, (char)(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    buf_putc(out, (char)(0xE0 | (cp >> 12)));
    buf_putc(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
    buf_putc(out, (char)(0x80 | (cp & 0x3F)));
  } else if (cp < 0x110000) {
    buf_putc(out, (char)(0xF0 | (cp >> 18)));
    buf_putc(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
    buf_putc(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
    buf_putc(out, (char)(0x80 | (cp & 0x3F)));
  } else {
    jfail(J, "invalid unicode code point");
    return -1;
  }
  return 0;
}

static int jhex4(JParse *J, unsigned *out) {
  if (J->end - J->p < 4) { jfail(J, "truncated \\u escape"); return -1; }
  unsigned v = 0;
  for (int i = 0; i < 4; i++) {
    char c = J->p[i];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
    else { jfail(J, "bad \\u escape"); return -1; }
  }
  J->p += 4;
  *out = v;
  return 0;
}

static char *jstring_raw(JParse *J) {
  if (J->p >= J->end || *J->p != '"') {
    jfail(J, "expected string");
    return NULL;
  }
  J->p++;
  Buf b;
  buf_init(&b);
  while (J->p < J->end && *J->p != '"') {
    char c = *J->p;
    if ((unsigned char)c < 0x20) {
      jfail(J, "unescaped control character in string");
      buf_free(&b);
      return NULL;
    }
    if (c != '\\') {
      buf_putc(&b, c);
      J->p++;
      continue;
    }
    J->p++;
    if (J->p >= J->end) {
      jfail(J, "truncated escape");
      buf_free(&b);
      return NULL;
    }
    char e = *J->p++;
    switch (e) {
      case '"': buf_putc(&b, '"'); break;
      case '\\': buf_putc(&b, '\\'); break;
      case '/': buf_putc(&b, '/'); break;
      case 'b': buf_putc(&b, '\b'); break;
      case 'f': buf_putc(&b, '\f'); break;
      case 'n': buf_putc(&b, '\n'); break;
      case 'r': buf_putc(&b, '\r'); break;
      case 't': buf_putc(&b, '\t'); break;
      case 'u': {
        unsigned cp;
        if (jhex4(J, &cp) != 0) { buf_free(&b); return NULL; }
        if (cp >= 0xD800 && cp <= 0xDBFF) { /* high surrogate */
          if (J->end - J->p < 6 || J->p[0] != '\\' || J->p[1] != 'u') {
            jfail(J, "lone surrogate escape");
            buf_free(&b);
            return NULL;
          }
          J->p += 2;
          unsigned lo;
          if (jhex4(J, &lo) != 0) { buf_free(&b); return NULL; }
          if (lo < 0xDC00 || lo > 0xDFFF) {
            jfail(J, "bad low surrogate");
            buf_free(&b);
            return NULL;
          }
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
          jfail(J, "unpaired low surrogate");
          buf_free(&b);
          return NULL;
        }
        if (jutf8(J, cp, &b) != 0) { buf_free(&b); return NULL; }
        break;
      }
      default:
        jfail(J, "unknown escape sequence");
        buf_free(&b);
        return NULL;
    }
  }
  if (J->p >= J->end || *J->p != '"') {
    jfail(J, "unterminated string");
    buf_free(&b);
    return NULL;
  }
  J->p++;
  return buf_take(&b);
}

static Json *jvalue(JParse *J, int depth) {
  if (depth > JSON_MAX_DEPTH) {
    jfail(J, "JSON nested too deeply");
    return NULL;
  }
  jskip(J);
  if (J->p >= J->end) {
    jfail(J, "unexpected end of input");
    return NULL;
  }
  char c = *J->p;
  if (c == '{') {
    J->p++;
    Json *o = json_obj();
    jskip(J);
    if (J->p < J->end && *J->p == '}') {
      J->p++;
      return o;
    }
    for (;;) {
      jskip(J);
      char *k = jstring_raw(J);
      if (!k) { json_free(o); return NULL; }
      jskip(J);
      if (J->p >= J->end || *J->p != ':') {
        jfail(J, "expected ':' after object key");
        free(k);
        json_free(o);
        return NULL;
      }
      J->p++;
      Json *v = jvalue(J, depth + 1);
      if (!v) { free(k); json_free(o); return NULL; }
      if (json_obj_has(o, k)) {
        jfail(J, "duplicate object key");
        free(k);
        json_free(v);
        json_free(o);
        return NULL;
      }
      json_obj_set(o, k, v);
      free(k);
      jskip(J);
      if (J->p < J->end && *J->p == ',') { J->p++; continue; }
      if (J->p < J->end && *J->p == '}') { J->p++; return o; }
      jfail(J, "expected ',' or '}'");
      json_free(o);
      return NULL;
    }
  }
  if (c == '[') {
    J->p++;
    Json *a = json_arr();
    jskip(J);
    if (J->p < J->end && *J->p == ']') {
      J->p++;
      return a;
    }
    for (;;) {
      Json *v = jvalue(J, depth + 1);
      if (!v) { json_free(a); return NULL; }
      json_arr_push(a, v);
      jskip(J);
      if (J->p < J->end && *J->p == ',') { J->p++; continue; }
      if (J->p < J->end && *J->p == ']') { J->p++; return a; }
      jfail(J, "expected ',' or ']'");
      json_free(a);
      return NULL;
    }
  }
  if (c == '"') {
    char *s = jstring_raw(J);
    if (!s) return NULL;
    Json *j = json_new(JSON_STR);
    j->u.str = s;
    return j;
  }
  if (c == 't' && J->end - J->p >= 4 && memcmp(J->p, "true", 4) == 0) {
    J->p += 4;
    return json_bool(1);
  }
  if (c == 'f' && J->end - J->p >= 5 && memcmp(J->p, "false", 5) == 0) {
    J->p += 5;
    return json_bool(0);
  }
  if (c == 'n' && J->end - J->p >= 4 && memcmp(J->p, "null", 4) == 0) {
    J->p += 4;
    return json_new(JSON_NULL);
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    /* Copy a bounded prefix so strtod never reads past the input buffer. */
    char tmp[80];
    size_t rem = (size_t)(J->end - J->p);
    size_t n = rem < sizeof tmp - 1 ? rem : sizeof tmp - 1;
    memcpy(tmp, J->p, n);
    tmp[n] = 0;
    char *endp = NULL;
    double v = strtod(tmp, &endp);
    if (endp == tmp) {
      jfail(J, "invalid number");
      return NULL;
    }
    if (tmp[0] == '0' && endp - tmp > 1 && tmp[1] >= '0' && tmp[1] <= '9') {
      jfail(J, "leading zeros are not allowed");
      return NULL;
    }
    if (endp == tmp + n && rem > n) {
      /* the number was truncated by our 79-byte window: absurdly long */
      jfail(J, "number too long");
      return NULL;
    }
    J->p += (size_t)(endp - tmp);
    return json_num(v);
  }
  jfail(J, "unexpected character");
  return NULL;
}

Json *json_parse(const char *text, size_t len, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  JParse J;
  J.base = text;
  J.p = text;
  J.end = text + len;
  J.err = err;
  J.errsz = errsz;
  J.failed = 0;
  Json *v = jvalue(&J, 0);
  if (!v) return NULL;
  jskip(&J);
  if (J.p != J.end) {
    jfail(&J, "trailing content after JSON value");
    json_free(v);
    return NULL;
  }
  return v;
}

/* ---- writer ------------------------------------------------------------ */

static void jdump_str(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    switch (c) {
      case '"': fputs("\\\"", out); break;
      case '\\': fputs("\\\\", out); break;
      case '\b': fputs("\\b", out); break;
      case '\f': fputs("\\f", out); break;
      case '\n': fputs("\\n", out); break;
      case '\r': fputs("\\r", out); break;
      case '\t': fputs("\\t", out); break;
      default:
        if (c < 0x20) fprintf(out, "\\u%04x", c);
        else fputc((char)c, out);
    }
  }
  fputc('"', out);
}

static void jdump_num(FILE *out, double n) {
  if (n == (double)(long long)n && fabs(n) < 1e15)
    fprintf(out, "%lld", (long long)n);
  else
    fprintf(out, "%.17g", n);
}

static void jdump(FILE *out, const Json *j, int pretty, int indent) {
  if (!j) { fputs("null", out); return; }
  switch (j->kind) {
    case JSON_NULL: fputs("null", out); break;
    case JSON_BOOL: fputs(j->u.b ? "true" : "false", out); break;
    case JSON_NUM: jdump_num(out, j->u.num); break;
    case JSON_STR: jdump_str(out, j->u.str ? j->u.str : ""); break;
    case JSON_ARR: {
      fputc('[', out);
      for (int i = 0; i < j->u.arr.len; i++) {
        if (i) fputc(',', out);
        if (pretty) {
          fputc('\n', out);
          for (int k = 0; k < indent + 1; k++) fputs("  ", out);
        }
        jdump(out, j->u.arr.items[i], pretty, indent + 1);
      }
      if (pretty && j->u.arr.len) {
        fputc('\n', out);
        for (int k = 0; k < indent; k++) fputs("  ", out);
      }
      fputc(']', out);
      break;
    }
    case JSON_OBJ: {
      fputc('{', out);
      for (int i = 0; i < j->u.obj.len; i++) {
        if (i) fputc(',', out);
        if (pretty) {
          fputc('\n', out);
          for (int k = 0; k < indent + 1; k++) fputs("  ", out);
        }
        jdump_str(out, j->u.obj.keys[i]);
        fputs(pretty ? ": " : ":", out);
        jdump(out, j->u.obj.vals[i], pretty, indent + 1);
      }
      if (pretty && j->u.obj.len) {
        fputc('\n', out);
        for (int k = 0; k < indent; k++) fputs("  ", out);
      }
      fputc('}', out);
      break;
    }
  }
}

char *json_dump(const Json *j, int pretty) {
  FILE *f = tmpfile();
  if (!f) return NULL;
  jdump(f, j, pretty, 0);
  if (pretty) fputc('\n', f);
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return NULL; }
  rewind(f);
  char *out = por_alloc((size_t)sz + 1);
  if (sz > 0 && fread(out, 1, (size_t)sz, f) != (size_t)sz) {
    fclose(f);
    free(out);
    return NULL;
  }
  fclose(f);
  out[sz] = 0;
  return out;
}
