#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA native functions: the primitives the standard library is built on.
 *
 * These are the only places where the runtime talks to the host OS. Every
 * native receives its arguments on the VM stack (rooted for the GC) and
 * reports failures with vm_raise_msg, which the interpreter turns into a
 * catchable POORIA Error.
 */

#include "vm.h"
#include <math.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "portable.h"
#include "json.h"
#include "fs.h"
#include "net.h"
#include "binio.h"
#include <errno.h>
#include "http.h"

/* ---- small helpers ---------------------------------------------------- */

static int arg_is(Value *args, int argc, int i, ObjKind k) {
  return argc > i && is_obj(args[i], k);
}
static void bad_arg(VM *vm, const char *fn, int i, const char *want) {
  vm_raise_msg(vm, "fault", "%s: argument %d must be %s", fn, i + 1, want);
}

/* ---- prelude ---------------------------------------------------------- */

static Value n_print(VM *vm, Value *args, int argc) {
  (void)argc;
  Buf b;
  buf_init(&b);
  value_to_text(vm, args[0], &b);
  fwrite(b.data ? b.data : "", 1, b.len, vm->out);
  fputc('\n', vm->out);
  fflush(vm->out);
  buf_free(&b);
  return val_nil();
}

static Value n_input(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "input", 0, "Text"); return val_nil(); }
  Str *prompt = (Str *)args[0].o;
  fwrite(prompt->bytes, 1, (size_t)prompt->len, vm->out);
  fflush(vm->out);

  Buf b;
  buf_init(&b);
  int c;
  int got = 0;
  while ((c = fgetc(vm->in)) != EOF) {
    got = 1;
    if (c == '\n') break;
    buf_putc(&b, (char)c);
  }
  if (!got && b.len == 0) {
    buf_free(&b);
    vm_raise_msg(vm, "io", "end of input");
    return val_nil();
  }
  /* strip a trailing CR (CRLF input) */
  if (b.len > 0 && b.data[b.len - 1] == '\r') b.len--, b.data[b.len] = 0;
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_len(VM *vm, Value *args, int argc) {
  (void)argc;
  Value v = args[0];
  if (is_obj(v, OBJ_STR)) return val_int(str_char_count((Str *)v.o));
  if (is_obj(v, OBJ_LIST)) return val_int(((List *)v.o)->len);
  if (is_obj(v, OBJ_MAP)) return val_int(((Map *)v.o)->len);
  bad_arg(vm, "len", 0, "Text, List or Map");
  return val_nil();
}

static Value n_type_of(VM *vm, Value *args, int argc) {
  (void)argc;
  const char *name;
  Value v = args[0];
  switch (v.tag) {
    case VAL_NIL: name = "Nil"; break;
    case VAL_BOOL: name = "Bool"; break;
    case VAL_INT: name = "Int"; break;
    case VAL_NUM: name = "Num"; break;
    default:
      switch (v.o->kind) {
        case OBJ_STR: name = "Text"; break;
        case OBJ_LIST: name = "List"; break;
        case OBJ_MAP: name = "Map"; break;
        case OBJ_REC: name = vm->im->records[((Rec *)v.o)->rec_idx].name; break;
        case OBJ_CLOSURE: case OBJ_NATIVE: name = "Func"; break;
        case OBJ_MODULE: name = "Module"; break;
        case OBJ_ERROR: name = "Error"; break;
        case OBJ_ITER: name = "Iterator"; break;
        default: name = "Object"; break;
      }
  }
  return val_obj(str_new(vm, name, (int)strlen(name)));
}

static Value n_to_text(VM *vm, Value *args, int argc) {
  (void)argc;
  Buf b;
  buf_init(&b);
  value_to_text(vm, args[0], &b);
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_to_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "to_int", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  char *end = NULL;
  long long v = strtoll(s->bytes, &end, 10);
  if (end == s->bytes || *end != 0) {
    vm_raise_msg(vm, "fault", "to_int: cannot parse \"%s\" as Int", s->bytes);
    return val_nil();
  }
  return val_int((int64_t)v);
}

static Value n_to_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "to_num", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  char *end = NULL;
  double v = strtod(s->bytes, &end);
  if (end == s->bytes || *end != 0) {
    vm_raise_msg(vm, "fault", "to_num: cannot parse \"%s\" as Num", s->bytes);
    return val_nil();
  }
  return val_num(v);
}

/* ---- math ------------------------------------------------------------- */

#define MATH1(cname, fn)                                                  \
  static Value cname(VM *vm, Value *args, int argc) {                     \
    (void)vm; (void)argc;                                                 \
    if (args[0].tag != VAL_NUM) { bad_arg(vm, #fn, 0, "Num"); return val_nil(); } \
    return val_num(fn(args[0].n));                                        \
  }

MATH1(n_sqrt, sqrt)
MATH1(n_sin, sin)
MATH1(n_cos, cos)
MATH1(n_tan, tan)
MATH1(n_exp, exp)

static Value n_log(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "log", 0, "Num"); return val_nil(); }
  if (args[0].n <= 0) { vm_raise_msg(vm, "fault", "log: domain error"); return val_nil(); }
  return val_num(log(args[0].n));
}

static Value n_pow(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "pow: arguments must be Num");
    return val_nil();
  }
  return val_num(pow(args[0].n, args[1].n));
}

static Value n_atan2(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "atan2: arguments must be Num");
    return val_nil();
  }
  return val_num(atan2(args[0].n, args[1].n));
}

static Value n_abs_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "abs", 0, "Num"); return val_nil(); }
  return val_num(fabs(args[0].n));
}

static Value n_abs_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "iabs", 0, "Int"); return val_nil(); }
  if (args[0].i == INT64_MIN) { vm_raise_msg(vm, "fault", "iabs: integer overflow"); return val_nil(); }
  return val_int(args[0].i < 0 ? -args[0].i : args[0].i);
}

static Value n_floor(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "floor", 0, "Num"); return val_nil(); }
  double f = floor(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "floor: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_ceil(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "ceil", 0, "Num"); return val_nil(); }
  double f = ceil(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "ceil: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_round(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "round", 0, "Num"); return val_nil(); }
  double f = round(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "round: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_trunc(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "trunc", 0, "Num"); return val_nil(); }
  double f = trunc(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "trunc: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}

static Value n_min_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "min: arguments must be Num"); return val_nil();
  }
  return val_num(args[0].n < args[1].n ? args[0].n : args[1].n);
}
static Value n_max_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "max: arguments must be Num"); return val_nil();
  }
  return val_num(args[0].n > args[1].n ? args[0].n : args[1].n);
}

/* ---- strings ---------------------------------------------------------- */

static Value n_str_length(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_length", 0, "Text"); return val_nil(); }
  return val_int(str_char_count((Str *)args[0].o));
}

static Value n_str_slice(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_slice", 0, "Text"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[2].tag != VAL_INT) {
    bad_arg(vm, "str_slice", 1, "Int"); return val_nil();
  }
  Str *s = (Str *)args[0].o;
  int count = str_char_count(s);
  int64_t from = args[1].i, to = args[2].i;
  if (from < 0) from = 0;
  if (to > count) to = count;
  if (to < from) to = from;
  int b0 = str_byte_index(s, (int)from);
  int b1 = str_byte_index(s, (int)to);
  return val_obj(str_new(vm, s->bytes + b0, b1 - b0));
}

static Value n_str_find(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_find", 0, "Text"); return val_nil();
  }
  Str *h = (Str *)args[0].o, *n = (Str *)args[1].o;
  if (n->len == 0) return val_int(0);
  for (int i = 0; i + n->len <= h->len; i++) {
    if (memcmp(h->bytes + i, n->bytes, (size_t)n->len) == 0) {
      /* convert byte offset to a code point index */
      int cp = 0;
      for (int j = 0; j < i; j++)
        if (((unsigned char)h->bytes[j] & 0xC0) != 0x80) cp++;
      return val_int(cp);
    }
  }
  return val_int(-1);
}

static Value n_str_replace(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR) ||
      !arg_is(args, argc, 2, OBJ_STR)) {
    bad_arg(vm, "str_replace", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *from = (Str *)args[1].o, *to = (Str *)args[2].o;
  Buf b;
  buf_init(&b);
  if (from->len == 0) {
    buf_write(&b, s->bytes, (size_t)s->len);
  } else {
    int i = 0;
    while (i < s->len) {
      if (i + from->len <= s->len && memcmp(s->bytes + i, from->bytes, (size_t)from->len) == 0) {
        buf_write(&b, to->bytes, (size_t)to->len);
        i += from->len;
      } else {
        buf_putc(&b, s->bytes[i]);
        i++;
      }
    }
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_split(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_split", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *sep = (Str *)args[1].o;
  List *l = list_new(vm, 4);
  vm_push(vm, val_obj(l)); /* root while allocating pieces */
  if (sep->len == 0) {
    /* split into code points */
    int i = 0;
    while (i < s->len) {
      int cl = 0;
      str_char_at(s, i, &cl);
      Str *piece = str_new(vm, s->bytes + i, cl);
      list_push_value(vm, l, val_obj(piece));
      i += cl;
    }
  } else {
    int start = 0, i = 0;
    while (i < s->len) {
      if (i + sep->len <= s->len && memcmp(s->bytes + i, sep->bytes, (size_t)sep->len) == 0) {
        Str *piece = str_new(vm, s->bytes + start, i - start);
        list_push_value(vm, l, val_obj(piece));
        i += sep->len;
        start = i;
      } else i++;
    }
    Str *piece = str_new(vm, s->bytes + start, s->len - start);
    list_push_value(vm, l, val_obj(piece));
  }
  vm_pop(vm);
  return val_obj(l);
}

static Value n_str_upper(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_upper", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    char c = s->bytes[i];
    buf_putc(&b, (c >= 'a' && c <= 'z') ? (char)(c - 32) : c);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_lower(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_lower", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    char c = s->bytes[i];
    buf_putc(&b, (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static int is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static Value n_str_trim(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_trim", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  int a = 0, b = s->len;
  while (a < b && is_space(s->bytes[a])) a++;
  while (b > a && is_space(s->bytes[b - 1])) b--;
  return val_obj(str_new(vm, s->bytes + a, b - a));
}

static Value n_str_starts_with(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_starts_with", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *p = (Str *)args[1].o;
  return val_bool(p->len <= s->len && memcmp(s->bytes, p->bytes, (size_t)p->len) == 0);
}

static Value n_str_ends_with(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_ends_with", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *p = (Str *)args[1].o;
  return val_bool(p->len <= s->len &&
                  memcmp(s->bytes + s->len - p->len, p->bytes, (size_t)p->len) == 0);
}

static Value n_str_join(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_join", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  Str *sep = (Str *)args[1].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < l->len; i++) {
    if (i > 0) buf_write(&b, sep->bytes, (size_t)sep->len);
    value_to_text(vm, l->items[i], &b);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_repeat(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || args[1].tag != VAL_INT) {
    bad_arg(vm, "str_repeat", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o;
  int64_t n = args[1].i;
  if (n < 0) { vm_raise_msg(vm, "fault", "str_repeat: count must be >= 0"); return val_nil(); }
  if (n > 10 * 1000 * 1000 || n * (int64_t)s->len > 100 * 1000 * 1000) {
    vm_raise_msg(vm, "fault", "str_repeat: result too large");
    return val_nil();
  }
  Buf b;
  buf_init(&b);
  for (int64_t i = 0; i < n; i++) buf_write(&b, s->bytes, (size_t)s->len);
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_chr(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "chr", 0, "Int"); return val_nil(); }
  int64_t cp = args[0].i;
  char buf[5];
  int n = 0;
  if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    vm_raise_msg(vm, "fault", "chr: %lld is not a valid code point", (long long)cp);
    return val_nil();
  }
  if (cp < 0x80) { buf[n++] = (char)cp; }
  else if (cp < 0x800) {
    buf[n++] = (char)(0xC0 | (cp >> 6));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    buf[n++] = (char)(0xE0 | (cp >> 12));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else {
    buf[n++] = (char)(0xF0 | (cp >> 18));
    buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  }
  return val_obj(str_new(vm, buf, n));
}

static Value n_ord(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "ord", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  if (s->len == 0) { vm_raise_msg(vm, "fault", "ord: empty Text"); return val_nil(); }
  unsigned char c = (unsigned char)s->bytes[0];
  int64_t cp;
  if (c < 0x80) cp = c;
  else if ((c & 0xE0) == 0xC0) cp = ((c & 0x1F) << 6) | (s->bytes[1] & 0x3F);
  else if ((c & 0xF0) == 0xE0)
    cp = ((c & 0x0F) << 12) | ((s->bytes[1] & 0x3F) << 6) | (s->bytes[2] & 0x3F);
  else if ((c & 0xF8) == 0xF0)
    cp = ((c & 0x07) << 18) | ((s->bytes[1] & 0x3F) << 12) |
         ((s->bytes[2] & 0x3F) << 6) | (s->bytes[3] & 0x3F);
  else cp = c;
  return val_int(cp);
}

/* ---- collections ------------------------------------------------------ */

static Value n_list_push(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_push", 0, "List"); return val_nil(); }
  list_push_value(vm, (List *)args[0].o, args[1]);
  return args[0];
}

static Value n_list_pop(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_pop", 0, "List"); return val_nil(); }
  List *l = (List *)args[0].o;
  if (l->len == 0) { vm_raise_msg(vm, "fault", "list_pop: list is empty"); return val_nil(); }
  return l->items[--l->len];
}

static Value n_list_insert(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || args[1].tag != VAL_INT) {
    bad_arg(vm, "list_insert", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  int64_t at = args[1].i;
  if (at < 0 || at > l->len) {
    vm_raise_msg(vm, "fault", "list_insert: index %lld out of bounds (length %d)",
                 (long long)at, l->len);
    return val_nil();
  }
  list_push_value(vm, l, val_nil()); /* grow */
  for (int64_t i = l->len - 1; i > at; i--) l->items[i] = l->items[i - 1];
  l->items[at] = args[2];
  return args[0];
}

static Value n_list_remove_at(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || args[1].tag != VAL_INT) {
    bad_arg(vm, "list_remove_at", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  int64_t at = args[1].i;
  if (at < 0 || at >= l->len) {
    vm_raise_msg(vm, "fault", "list_remove_at: index %lld out of bounds (length %d)",
                 (long long)at, l->len);
    return val_nil();
  }
  Value v = l->items[at];
  for (int64_t i = at; i < l->len - 1; i++) l->items[i] = l->items[i + 1];
  l->len--;
  return v;
}

static Value n_list_index_of(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_index_of", 0, "List"); return val_nil(); }
  List *l = (List *)args[0].o;
  for (int i = 0; i < l->len; i++)
    if (value_eq(l->items[i], args[1])) return val_int(i);
  return val_int(-1);
}

static Value n_map_keys(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_keys", 0, "Map"); return val_nil(); }
  Map *m = (Map *)args[0].o;
  List *l = list_new(vm, m->len);
  int n = 0;
  for (int i = 0; i < m->cap; i++)
    if (m->state[i] == 1) l->items[n++] = m->keys[i];
  l->len = n;
  return val_obj(l);
}

static Value n_map_values(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_values", 0, "Map"); return val_nil(); }
  Map *m = (Map *)args[0].o;
  List *l = list_new(vm, m->len);
  int n = 0;
  for (int i = 0; i < m->cap; i++)
    if (m->state[i] == 1) l->items[n++] = m->vals[i];
  l->len = n;
  return val_obj(l);
}

static Value n_map_has(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_has", 0, "Map"); return val_nil(); }
  Value out;
  return val_bool(map_get((Map *)args[0].o, args[1], &out));
}

static Value n_map_remove(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_remove", 0, "Map"); return val_nil(); }
  return val_bool(map_delete((Map *)args[0].o, args[1]));
}

/* generic three-way comparison for sorting: -1, 0, 1 */
static Value n_cmp(VM *vm, Value *args, int argc) {
  (void)argc;
  Value a = args[0], b = args[1];
  int c = 0;
  if (a.tag == VAL_INT && b.tag == VAL_INT) c = a.i < b.i ? -1 : a.i > b.i ? 1 : 0;
  else if (a.tag == VAL_NUM && b.tag == VAL_NUM) c = a.n < b.n ? -1 : a.n > b.n ? 1 : 0;
  else if (a.tag == VAL_INT && b.tag == VAL_NUM) c = (double)a.i < b.n ? -1 : (double)a.i > b.n ? 1 : 0;
  else if (a.tag == VAL_NUM && b.tag == VAL_INT) c = a.n < (double)b.i ? -1 : a.n > (double)b.i ? 1 : 0;
  else if (is_obj(a, OBJ_STR) && is_obj(b, OBJ_STR)) {
    Str *x = (Str *)a.o, *y = (Str *)b.o;
    int n = x->len < y->len ? x->len : y->len;
    int r = memcmp(x->bytes, y->bytes, (size_t)n);
    c = r != 0 ? (r < 0 ? -1 : 1) : (x->len < y->len ? -1 : x->len > y->len ? 1 : 0);
  } else {
    vm_raise_msg(vm, "fault", "cmp: cannot compare %s and %s",
                 vm_type_name(vm, a), vm_type_name(vm, b));
    return val_nil();
  }
  return val_int(c);
}

static Value n_eq(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  return val_bool(value_eq(args[0], args[1]));
}

/* ---- io / filesystem / time ------------------------------------------ */

static Value n_read_line(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  Buf b;
  buf_init(&b);
  int c, got = 0;
  while ((c = fgetc(vm->in)) != EOF) {
    got = 1;
    if (c == '\n') break;
    buf_putc(&b, (char)c);
  }
  if (!got) {
    buf_free(&b);
    vm_raise_msg(vm, "io", "end of input");
    return val_nil();
  }
  if (b.len > 0 && b.data[b.len - 1] == '\r') b.len--, b.data[b.len] = 0;
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_exit(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "exit", 0, "Int"); return val_nil(); }
  vm->exit_requested = 1;
  vm->exit_code = (int)args[0].i;
  fflush(vm->out);
  return val_nil();
}

static Str *read_whole_file(VM *vm, const char *path, int *ok) {
  *ok = 0;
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
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  *ok = 1;
  return s;
}

static Value n_read_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "read_file", 0, "Text"); return val_nil(); }
  int ok = 0;
  Str *s = read_whole_file(vm, ((Str *)args[0].o)->bytes, &ok);
  if (!ok) {
    vm_raise_msg(vm, "io", "read_file: cannot read \"%s\"", ((Str *)args[0].o)->bytes);
    return val_nil();
  }
  return val_obj(s);
}

static int write_file_impl(VM *vm, const char *path, const char *data, size_t len, int append) {
  FILE *f = fopen(path, append ? "ab" : "wb");
  if (!f) return 0;
  size_t w = fwrite(data, 1, len, f);
  int bad = (w != len) || ferror(f);
  fclose(f);
  (void)vm;
  return !bad;
}

static Value n_write_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "write_file", 0, "Text"); return val_nil();
  }
  Str *p = (Str *)args[0].o, *d = (Str *)args[1].o;
  if (!write_file_impl(vm, p->bytes, d->bytes, (size_t)d->len, 0)) {
    vm_raise_msg(vm, "io", "write_file: cannot write \"%s\"", p->bytes);
  }
  return val_nil();
}

static Value n_append_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "append_file", 0, "Text"); return val_nil();
  }
  Str *p = (Str *)args[0].o, *d = (Str *)args[1].o;
  if (!write_file_impl(vm, p->bytes, d->bytes, (size_t)d->len, 1)) {
    vm_raise_msg(vm, "io", "append_file: cannot append \"%s\"", p->bytes);
  }
  return val_nil();
}

static Value n_fs_exists(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_exists", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0);
}

static Value n_fs_remove(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_remove", 0, "Text"); return val_nil(); }
  const char *p = ((Str *)args[0].o)->bytes;
  if (remove(p) != 0) vm_raise_msg(vm, "io", "fs_remove: cannot remove \"%s\"", p);
  return val_nil();
}

static Value n_fs_mkdir(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_mkdir", 0, "Text"); return val_nil(); }
  const char *p = ((Str *)args[0].o)->bytes;
  if (mkdir(p, 0755) != 0) {
    struct stat st;
    if (!(stat(p, &st) == 0 && S_ISDIR(st.st_mode)))
      vm_raise_msg(vm, "io", "fs_mkdir: cannot create \"%s\"", p);
  }
  return val_nil();
}

static Value n_fs_is_file(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_is_file", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0 && S_ISREG(st.st_mode));
}

static Value n_fs_is_dir(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_is_dir", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0 && S_ISDIR(st.st_mode));
}

static int cmp_str_names(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static Value n_fs_list(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_list", 0, "Text"); return val_nil(); }
  const char *path = ((Str *)args[0].o)->bytes;
  DIR *d = opendir(path);
  if (!d) {
    vm_raise_msg(vm, "io", "fs_list: cannot open \"%s\"", path);
    return val_nil();
  }
  Vec names;
  vec_init(&names);
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    vec_push(&names, por_strdup(ent->d_name));
  }
  closedir(d);
  qsort(names.items, (size_t)names.len, sizeof(char *), cmp_str_names);

  List *l = list_new(vm, names.len);
  vm_push(vm, val_obj(l));
  for (int i = 0; i < names.len; i++) {
    Str *s = str_new(vm, (char *)names.items[i], (int)strlen((char *)names.items[i]));
    list_push_value(vm, l, val_obj(s));
    free(names.items[i]);
  }
  vec_free(&names);
  vm_pop(vm);
  return val_obj(l);
}

static Value n_now_ms(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return val_int((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static Value n_clock_s(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return val_num((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
}

static Value n_sleep_ms(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (args[0].tag != VAL_INT || args[0].i < 0) {
    bad_arg(vm, "sleep_ms", 0, "Int >= 0");
    return val_nil();
  }
  struct timespec ts;
  ts.tv_sec = args[0].i / 1000;
  ts.tv_nsec = (args[0].i % 1000) * 1000000L;
  nanosleep(&ts, NULL);
  return val_nil();
}

static Value n_date_map(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  time_t t = time(NULL);
  struct tm tmv;
  localtime_r(&t, &tmv);
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj(m)); /* root while allocating keys */
  struct { const char *k; int v; } fields[] = {
    {"year", tmv.tm_year + 1900}, {"month", tmv.tm_mon + 1}, {"day", tmv.tm_mday},
    {"hour", tmv.tm_hour}, {"minute", tmv.tm_min}, {"second", tmv.tm_sec},
    {"weekday", tmv.tm_wday},
  };
  for (int i = 0; i < 7; i++) {
    Str *k = str_new(vm, fields[i].k, (int)strlen(fields[i].k));
    map_set(vm, m, val_obj(k), val_int(fields[i].v));
    if (vm->has_error) break;
  }
  vm_pop(vm);
  return val_obj(m);
}

/* ---- the registry ----------------------------------------------------- */

/* assert(cond, msg): no-op when cond is true; raises an "assertion"
 * error with "assertion failed: <msg>" otherwise (used by `por test`). */
static Value n_assert(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_BOOL) {
    bad_arg(vm, "assert", 1, "Bool");
    return val_nil();
  }
  if (args[1].tag != VAL_OBJ || args[1].o->kind != OBJ_STR) {
    bad_arg(vm, "assert", 2, "Text");
    return val_nil();
  }
  if (!args[0].b) {
    Str *m = (Str *)args[1].o;
    vm_raise_msg(vm, "assertion", "assertion failed: %s", m->bytes);
  }
  return val_nil();
}

/* Conversion (spec 12.7): explicit, checked conversions from dynamic
 * (Any) values into concrete types. A mismatch raises a catchable
 * fault instead of silently reinterpreting the value. */
static Value n_expect_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag == VAL_INT) return args[0];
  vm_raise_msg(vm, "fault", "expected Int, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

static Value n_expect_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag == VAL_NUM) return args[0];
  if (args[0].tag == VAL_INT) return val_num((double)args[0].i);
  vm_raise_msg(vm, "fault", "expected Num, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

static Value n_expect_text(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag == VAL_OBJ && args[0].o->kind == OBJ_STR) return args[0];
  vm_raise_msg(vm, "fault", "expected Text, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

static Value n_expect_list(VM *vm, Value *args, int argc) {
  (void)argc;
  if (arg_is(args, argc, 0, OBJ_LIST)) return args[0];
  vm_raise_msg(vm, "fault", "expected List, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

static Value n_expect_func(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag == VAL_OBJ &&
      (args[0].o->kind == OBJ_CLOSURE || args[0].o->kind == OBJ_NATIVE))
    return args[0];
  vm_raise_msg(vm, "fault", "expected Func, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

static Value n_expect_map(VM *vm, Value *args, int argc) {
  (void)argc;
  if (arg_is(args, argc, 0, OBJ_MAP)) return args[0];
  vm_raise_msg(vm, "fault", "expected Map, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}

/* ---- JSON module (spec 12.8) ------------------------------------------ */

#define POR_JSON_MAX_DEPTH 64

/* Json DOM -> POORIA value. Containers already created are rooted by the
 * caller (vm_push); each child is rooted before it is inserted because
 * insertion may allocate and trigger a collection. */
static Value json_to_value(VM *vm, const Json *j, int depth) {
  if (depth > POR_JSON_MAX_DEPTH) return val_nil(); /* parser caps at 64 */
  switch (j->kind) {
    case JSON_NULL:
      return val_nil();
    case JSON_BOOL:
      return val_bool(j->u.b);
    case JSON_NUM: {
      double n = j->u.num;
      if (n == (double)(long long)n && n >= -9.0e15 && n <= 9.0e15)
        return val_int((long long)n); /* integral numbers are Int */
      return val_num(n);
    }
    case JSON_STR: {
      const char *t = j->u.str ? j->u.str : "";
      return val_obj(str_new(vm, t, (int)strlen(t)));
    }
    case JSON_ARR: {
      List *l = list_new(vm, j->u.arr.len);
      vm_push(vm, val_obj(l));
      for (int i = 0; i < j->u.arr.len; i++) {
        Value v = json_to_value(vm, j->u.arr.items[i], depth + 1);
        vm_push(vm, v);
        list_push_value(vm, l, v);
        vm_pop(vm);
      }
      vm_pop(vm);
      return val_obj(l);
    }
    case JSON_OBJ: {
      Map *m = map_new(vm, j->u.obj.len);
      vm_push(vm, val_obj(m));
      for (int i = 0; i < j->u.obj.len; i++) {
        Value k = val_obj(
            str_new(vm, j->u.obj.keys[i], (int)strlen(j->u.obj.keys[i])));
        vm_push(vm, k);
        Value v = json_to_value(vm, j->u.obj.vals[i], depth + 1);
        vm_push(vm, v);
        map_set(vm, m, k, v);
        vm_pop(vm);
        vm_pop(vm);
      }
      vm_pop(vm);
      return val_obj(m);
    }
  }
  return val_nil();
}

/* POORIA value -> Json DOM (plain malloc, no GC interaction). Returns
 * NULL with *ok = 0 for values JSON cannot represent (functions, errors,
 * modules, iterators) or when the depth limit is exceeded (cyclic or
 * absurdly nested structures). */
static Json *value_to_json(VM *vm, Value v, int depth, int *ok) {
  if (depth > POR_JSON_MAX_DEPTH) {
    *ok = 0;
    return NULL;
  }
  switch (v.tag) {
    case VAL_NIL: return json_new(JSON_NULL);
    case VAL_BOOL: return json_bool(v.b);
    case VAL_INT: return json_num((double)v.i);
    case VAL_NUM: return json_num(v.n);
    case VAL_OBJ: break;
    default: *ok = 0; return NULL;
  }
  switch (v.o->kind) {
    case OBJ_STR:
      return json_str(((Str *)v.o)->bytes);
    case OBJ_LIST: {
      List *l = (List *)v.o;
      Json *arr = json_arr();
      for (int i = 0; i < l->len; i++) {
        Json *e = value_to_json(vm, l->items[i], depth + 1, ok);
        if (!*ok) { json_free(arr); return NULL; }
        json_arr_push(arr, e);
      }
      return arr;
    }
    case OBJ_MAP: {
      Map *m = (Map *)v.o;
      Json *o = json_obj();
      char kbuf[80];
      for (int i = 0; i < m->cap; i++) {
        if (m->state[i] != 1) continue;
        Value kv = m->keys[i];
        const char *k = NULL;
        switch (kv.tag) {
          case VAL_OBJ:
            if (kv.o->kind == OBJ_STR) k = ((Str *)kv.o)->bytes;
            break;
          case VAL_INT:
            snprintf(kbuf, sizeof kbuf, "%lld", (long long)kv.i);
            k = kbuf;
            break;
          case VAL_BOOL: k = kv.b ? "true" : "false"; break;
          case VAL_NIL: k = "null"; break;
          case VAL_NUM:
            if (kv.n == (double)(long long)kv.n &&
                kv.n >= -9.0e15 && kv.n <= 9.0e15)
              snprintf(kbuf, sizeof kbuf, "%lld", (long long)kv.n);
            else
              snprintf(kbuf, sizeof kbuf, "%.17g", kv.n);
            k = kbuf;
            break;
          default: break;
        }
        if (!k) { json_free(o); *ok = 0; return NULL; }
        Json *e = value_to_json(vm, m->vals[i], depth + 1, ok);
        if (!*ok) { json_free(o); return NULL; }
        json_obj_set(o, k, e);
      }
      return o;
    }
    case OBJ_REC: {
      Rec *r = (Rec *)v.o;
      RecordDef *rd = &vm->im->records[r->rec_idx];
      Json *o = json_obj();
      for (int i = 0; i < rd->nfields; i++) {
        Json *e = value_to_json(vm, r->fields[i], depth + 1, ok);
        if (!*ok) { json_free(o); return NULL; }
        json_obj_set(o, rd->field_names[i], e);
      }
      return o;
    }
    default:
      *ok = 0; return NULL; /* Func / Error / Module / Iterator / Native */
  }
}

static Value n_json_parse(VM *vm, Value *args, int argc) {
  if (!arg_is(args, argc, 0, OBJ_STR)) {
    bad_arg(vm, "JSON.parse", 0, "Text");
    return val_nil();
  }
  Str *s = (Str *)args[0].o;
  char err[160];
  Json *j = json_parse(s->bytes, (size_t)s->len, err, sizeof err);
  if (!j) {
    vm_raise_msg(vm, "json", "JSON.parse: %s", err);
    return val_nil();
  }
  Value v = json_to_value(vm, j, 0);
  json_free(j);
  return v;
}

static Value json_stringify_impl(VM *vm, Value *args, int pretty) {
  int ok = 1;
  Json *j = value_to_json(vm, args[0], 0, &ok);
  if (!ok || !j) {
    vm_raise_msg(vm, "json",
                 "JSON.stringify: value is not JSON-serializable "
                 "(function/error/module, or nested deeper than %d)",
                 POR_JSON_MAX_DEPTH);
    return val_nil();
  }
  char *text = json_dump(j, pretty);
  json_free(j);
  if (!text) {
    vm_raise_msg(vm, "json", "JSON.stringify: out of memory");
    return val_nil();
  }
  if (pretty) { /* json_dump ends pretty output with a file-style newline */
    size_t L = strlen(text);
    if (L > 0 && text[L - 1] == '\n') text[L - 1] = 0;
  }
  Value out = val_obj(str_new(vm, text, (int)strlen(text)));
  free(text);
  return out;
}

static Value n_json_stringify(VM *vm, Value *args, int argc) {
  (void)argc;
  return json_stringify_impl(vm, args, 0);
}

static Value n_json_stringify_pretty(VM *vm, Value *args, int argc) {
  (void)argc;
  return json_stringify_impl(vm, args, 1);
}

static Value n_json_valid(VM *vm, Value *args, int argc) {
  if (!arg_is(args, argc, 0, OBJ_STR)) {
    bad_arg(vm, "JSON.valid", 0, "Text");
    return val_nil();
  }
  Str *s = (Str *)args[0].o;
  char err[160];
  Json *j = json_parse(s->bytes, (size_t)s->len, err, sizeof err);
  if (!j) return val_bool(0);
  json_free(j);
  return val_bool(1);
}

static Value n_expect_bool(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag == VAL_BOOL) return args[0];
  vm_raise_msg(vm, "fault", "expected Bool, got %s",
               vm_type_name(vm, args[0]));
  return val_nil();
}


/* --------------------------------------------------------------------
 * Net (spec 12.9): blocking TCP sockets. Handles are Int descriptors;
 * errors raise catchable faults with kind "net".
 * ------------------------------------------------------------------ */
static Value n_tcp_listen(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "tcp_listen", 0, "Text"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0 || args[1].i > 65535) {
    bad_arg(vm, "tcp_listen", 1, "Int in 0..65535"); return val_nil();
  }
  if (args[2].tag != VAL_INT || args[2].i < 0) {
    bad_arg(vm, "tcp_listen", 2, "Int >= 0"); return val_nil();
  }
  char err[256];
  int h = por_tcp_listen(((Str *)args[0].o)->bytes, (int)args[1].i,
                         (int)args[2].i, err, sizeof err);
  if (h < 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "listen failed");
    return val_nil();
  }
  return val_int(h);
}

static Value n_tcp_connect(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "tcp_connect", 0, "Text"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 1 || args[1].i > 65535) {
    bad_arg(vm, "tcp_connect", 1, "Int in 1..65535"); return val_nil();
  }
  if (args[2].tag != VAL_INT || args[2].i < 0) {
    bad_arg(vm, "tcp_connect", 2, "Int >= 0"); return val_nil();
  }
  char err[256];
  int h = por_tcp_connect(((Str *)args[0].o)->bytes, (int)args[1].i,
                          (int)args[2].i, err, sizeof err);
  if (h < 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "connect failed");
    return val_nil();
  }
  return val_int(h);
}

static Value n_tcp_accept(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_accept", 0, "Int socket handle"); return val_nil();
  }
  if (args[1].tag != VAL_INT || args[1].i < 0) {
    bad_arg(vm, "tcp_accept", 1, "Int >= 0"); return val_nil();
  }
  char err[256];
  int h = por_tcp_accept((int)args[0].i, (int)args[1].i, err, sizeof err);
  if (h < 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "accept failed");
    return val_nil();
  }
  return val_int(h);
}

static Value n_tcp_send(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_send", 0, "Int socket handle"); return val_nil();
  }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "tcp_send", 1, "Text"); return val_nil(); }
  Str *data = (Str *)args[1].o;
  char err[256];
  long n = por_tcp_send((int)args[0].i, data->bytes, (size_t)data->len,
                        err, sizeof err);
  if (n < 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "send failed");
    return val_nil();
  }
  return val_int(n);
}

static Value n_tcp_recv(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_recv", 0, "Int socket handle"); return val_nil();
  }
  if (args[1].tag != VAL_INT || args[1].i < 1 || args[1].i > 16777216) {
    bad_arg(vm, "tcp_recv", 1, "Int in 1..16777216"); return val_nil();
  }
  if (args[2].tag != VAL_INT || args[2].i < 0) {
    bad_arg(vm, "tcp_recv", 2, "Int >= 0"); return val_nil();
  }
  char err[256];
  size_t n = 0;
  char *buf = por_tcp_recv((int)args[0].i, (size_t)args[1].i, (int)args[2].i,
                           &n, err, sizeof err);
  if (!buf) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "recv failed");
    return val_nil();
  }
  Value v = val_obj(str_new(vm, buf, (int)n));
  free(buf);
  return v;
}

static Value n_tcp_close(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_close", 0, "Int socket handle"); return val_nil();
  }
  char err[256];
  if (por_tcp_close((int)args[0].i, err, sizeof err) != 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "close failed");
    return val_nil();
  }
  return val_bool(1);
}

static Value n_tcp_set_timeout(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_set_timeout", 0, "Int socket handle"); return val_nil();
  }
  if (args[1].tag != VAL_INT || args[1].i < 0) {
    bad_arg(vm, "tcp_set_timeout", 1, "Int >= 0"); return val_nil();
  }
  char err[256];
  if (por_tcp_set_timeout((int)args[0].i, (int)args[1].i, err, sizeof err) != 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "setsockopt failed");
    return val_nil();
  }
  return val_bool(1);
}

static Value n_tcp_local_port(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i <= 0) {
    bad_arg(vm, "tcp_local_port", 0, "Int socket handle"); return val_nil();
  }
  char err[256];
  int port = por_tcp_local_port((int)args[0].i, err, sizeof err);
  if (port < 0) {
    vm_raise_msg(vm, "net", "%s", err[0] ? err : "getsockname failed");
    return val_nil();
  }
  return val_int(port);
}

/* --------------------------------------------------------------------
 * HTTP client (spec 12.9). Returns Map with "status" (Int), "body"
 * (Text) and "headers" (Map[Text,Text], names lowercased). Errors
 * raise catchable faults with kind "http".
 * ------------------------------------------------------------------ */
static Value n_http_request(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "http_request", 0, "Text method"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "http_request", 1, "Text url"); return val_nil(); }
  if (!arg_is(args, argc, 2, OBJ_MAP)) { bad_arg(vm, "http_request", 2, "Map"); return val_nil(); }
  if (!arg_is(args, argc, 3, OBJ_STR)) { bad_arg(vm, "http_request", 3, "Text body"); return val_nil(); }
  if (args[4].tag != VAL_INT || args[4].i < 0) {
    bad_arg(vm, "http_request", 4, "Int >= 0"); return val_nil();
  }
  Map *hm = (Map *)args[2].o;
  if (hm->len > 32) {
    vm_raise_msg(vm, "http", "too many headers (max 32)");
    return val_nil();
  }
  const char **ha = NULL;
  int nh = 0;
  if (hm->len > 0) {
    ha = por_alloc((size_t)hm->len * 2 * sizeof(char *));
    for (int i = 0; i < hm->cap; i++) {
      if (hm->state[i] != 1) continue;
      if (!is_obj(hm->keys[i], OBJ_STR) || !is_obj(hm->vals[i], OBJ_STR)) {
        free(ha);
        vm_raise_msg(vm, "http", "header names and values must be Text");
        return val_nil();
      }
      ha[2 * nh] = ((Str *)hm->keys[i].o)->bytes;
      ha[2 * nh + 1] = ((Str *)hm->vals[i].o)->bytes;
      nh++;
    }
  }
  HttpOpts o;
  o.timeout_s = (int)((args[4].i + 999) / 1000); /* 0 = library default */
  o.max_bytes = 0;
  char err[512];
  int status = 0;
  char *hdrs = NULL;
  uint8_t *body = NULL;
  size_t blen = 0;
  int rc = http_request_mem(((Str *)args[0].o)->bytes, ((Str *)args[1].o)->bytes,
                            ha, nh, ((Str *)args[3].o)->bytes,
                            (size_t)((Str *)args[3].o)->len, &o, &status,
                            &hdrs, &body, &blen, err, sizeof err);
  free(ha);
  if (rc != 0) {
    free(hdrs);
    vm_raise_msg(vm, "http", "%s", err[0] ? err : "request failed");
    return val_nil();
  }

  /* response map: status, body, headers */
  Value resp = val_obj(map_new(vm, 3));
  vm_push(vm, resp);
  {
    Value k = val_obj(str_new(vm, "status", 6));
    vm_push(vm, k);
    map_set(vm, (Map *)resp.o, k, val_int(status));
    (void)vm_pop(vm);
  }
  {
    Value k = val_obj(str_new(vm, "body", 4));
    vm_push(vm, k);
    Value v = val_obj(str_new(vm, (const char *)body, (int)blen));
    vm_push(vm, v);
    map_set(vm, (Map *)resp.o, k, v);
    (void)vm_pop(vm);
    (void)vm_pop(vm);
  }
  free(body);
  {
    Value k = val_obj(str_new(vm, "headers", 7));
    vm_push(vm, k);
    Value hmap = val_obj(map_new(vm, 8));
    vm_push(vm, hmap);
    if (hdrs) {
      const char *line = hdrs;
      while (*line) {
        const char *nl = strchr(line, '\n');
        size_t L = nl ? (size_t)(nl - line) : strlen(line);
        if (L && line[L - 1] == '\r') L--;
        char *colon = L ? (char *)memchr(line, ':', L) : NULL;
        if (colon && colon > line && (size_t)(colon - line) < 128) {
          size_t kn = (size_t)(colon - line);
          const char *vs = colon + 1;
          size_t vl = L - kn - 1;
          while (vl && (*vs == ' ' || *vs == '\t')) { vs++; vl--; }
          while (vl && (vs[vl - 1] == ' ' || vs[vl - 1] == '\t')) vl--;
          char kbuf[128];
          for (size_t i = 0; i < kn; i++) {
            char ch = line[i];
            kbuf[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
          }
          Value hk = val_obj(str_new(vm, kbuf, (int)kn));
          vm_push(vm, hk);
          Value hv = val_obj(str_new(vm, vs, (int)vl));
          vm_push(vm, hv);
          map_set(vm, (Map *)hmap.o, hk, hv);
          (void)vm_pop(vm);
          (void)vm_pop(vm);
        }
        if (!nl) break;
        line = nl + 1;
      }
    }
    map_set(vm, (Map *)resp.o, k, hmap);
    (void)vm_pop(vm);
    (void)vm_pop(vm);
  }
  free(hdrs);
  (void)vm_pop(vm);
  return resp;
}


/* --------------------------------------------------------------------
 * Files expansion (spec 12.5): metadata, copy/move, paths, temp, cwd,
 * environment. Errors raise catchable faults with kind "fs".
 * ------------------------------------------------------------------ */
static void fs_fault(VM *vm, const char *what, const char *path,
                     const char *detail) {
  if (detail && *detail)
    vm_raise_msg(vm, "fs", "%s '%s': %s", what, path ? path : "", detail);
  else
    vm_raise_msg(vm, "fs", "%s '%s'", what, path ? path : "");
}

static Value n_fs_size(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_size", 0, "Text"); return val_nil(); }
  const char *path = ((Str *)args[0].o)->bytes;
  long sz = fs_file_size(path);
  if (sz < 0) {
    if (!fs_exists(path)) fs_fault(vm, "cannot stat", path, "no such file");
    else fs_fault(vm, "cannot stat", path, "not a regular file");
    return val_nil();
  }
  return val_int(sz);
}

static Value n_fs_mtime(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_mtime", 0, "Text"); return val_nil(); }
  const char *path = ((Str *)args[0].o)->bytes;
  long long t = fs_mtime(path);
  if (t < 0) {
    fs_fault(vm, "cannot stat", path, "no such file");
    return val_nil();
  }
  return val_int(t);
}

static Value n_fs_copy(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_copy", 0, "Text"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "fs_copy", 1, "Text"); return val_nil(); }
  char *err = NULL;
  if (fs_copy(((Str *)args[0].o)->bytes, ((Str *)args[1].o)->bytes, &err) != 0) {
    fs_fault(vm, "cannot copy", ((Str *)args[0].o)->bytes, err ? err : "unknown");
    free(err);
    return val_nil();
  }
  free(err);
  return val_nil();
}

static Value n_fs_move(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_move", 0, "Text"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "fs_move", 1, "Text"); return val_nil(); }
  const char *from = ((Str *)args[0].o)->bytes;
  const char *to = ((Str *)args[1].o)->bytes;
  if (fs_rename(from, to) != 0) {
    fs_fault(vm, "cannot move", from, strerror(errno));
    return val_nil();
  }
  return val_nil();
}

static Value n_fs_rmdir(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_rmdir", 0, "Text"); return val_nil(); }
  char *err = NULL;
  if (fs_rmdir(((Str *)args[0].o)->bytes, &err) != 0) {
    fs_fault(vm, "cannot remove directory", ((Str *)args[0].o)->bytes,
             err ? err : "unknown");
    free(err);
    return val_nil();
  }
  free(err);
  return val_nil();
}

static Value n_fs_remove_all(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_remove_all", 0, "Text"); return val_nil(); }
  const char *path = ((Str *)args[0].o)->bytes;
  if (fs_rm_rf(path) != 0) {
    fs_fault(vm, "cannot remove", path, strerror(errno));
    return val_nil();
  }
  return val_nil();
}

static Value n_fs_join(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_join", 0, "Text"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "fs_join", 1, "Text"); return val_nil(); }
  char *j = fs_join(((Str *)args[0].o)->bytes, ((Str *)args[1].o)->bytes);
  Value v = val_obj(str_new(vm, j, (int)strlen(j)));
  free(j);
  return v;
}

static Value n_fs_normalize(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_normalize", 0, "Text"); return val_nil(); }
  char *p = fs_normalize(((Str *)args[0].o)->bytes);
  Value v = val_obj(str_new(vm, p, (int)strlen(p)));
  free(p);
  return v;
}

static Value n_fs_temp_file(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  char *p = fs_temp_file();
  if (!p) {
    vm_raise_msg(vm, "fs", "cannot create temp file");
    return val_nil();
  }
  Value v = val_obj(str_new(vm, p, (int)strlen(p)));
  free(p);
  return v;
}

static Value n_fs_temp_dir(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  char *p = fs_temp_dir();
  if (!p) {
    vm_raise_msg(vm, "fs", "cannot create temp directory");
    return val_nil();
  }
  Value v = val_obj(str_new(vm, p, (int)strlen(p)));
  free(p);
  return v;
}

static Value n_fs_cwd(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  char *p = fs_cwd();
  if (!p) {
    vm_raise_msg(vm, "fs", "cannot read working directory");
    return val_nil();
  }
  Value v = val_obj(str_new(vm, p, (int)strlen(p)));
  free(p);
  return v;
}

static Value n_fs_is_symlink(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_is_symlink", 0, "Text"); return val_nil(); }
  return val_bool(fs_is_symlink(((Str *)args[0].o)->bytes));
}

static Value n_fs_env_get(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_env_get", 0, "Text"); return val_nil(); }
  const char *name = ((Str *)args[0].o)->bytes;
  const char *v = getenv(name);
  return val_obj(str_new(vm, v ? v : "", v ? (int)strlen(v) : 0));
}

static Value n_fs_lock(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_lock", 0, "Text"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0) {
    bad_arg(vm, "fs_lock", 1, "Int >= 0"); return val_nil();
  }
  return val_bool(fs_lock(((Str *)args[0].o)->bytes, (int)args[1].i) == 0);
}

static Value n_fs_unlock(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_unlock", 0, "Text"); return val_nil(); }
  return val_bool(fs_unlock(((Str *)args[0].o)->bytes) == 0);
}

static Value n_fs_env_set(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_env_set", 0, "Text"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "fs_env_set", 1, "Text"); return val_nil(); }
  const char *name = ((Str *)args[0].o)->bytes;
  const char *val = ((Str *)args[1].o)->bytes;
  if (!strchr(name, '=')) {
#ifdef _WIN32
    if (_putenv_s(name, val) != 0)
#else
    if (setenv(name, val, 1) != 0)
#endif
    {
      fs_fault(vm, "cannot set environment variable", name, strerror(errno));
      return val_nil();
    }
  }
  return val_nil();
}


/* ---- binary I/O (spec 12.10) ------------------------------------------ */

/* Convert a List[Int] argument into a freshly malloc'd byte buffer.
 * Every element must be an Int in 0..255; failures raise and leave
 * *out untouched. Caller frees *out. */
static int bin_list_bytes(VM *vm, const char *fn, int idx, Value v,
                          unsigned char **out, size_t *n) {
  if (!arg_is(&v, 1, 0, OBJ_LIST)) { bad_arg(vm, fn, idx, "List[Int]"); return 0; }
  List *l = (List *)v.o;
  if (l->len > BIN_MAX_WRITE) {
    vm_raise_msg(vm, "fault", "%s: too many bytes (max %d)", fn, BIN_MAX_WRITE);
    return 0;
  }
  size_t count = (size_t)l->len;
  unsigned char *buf = (unsigned char *)malloc(count ? count : 1);
  if (!buf) {
    vm_raise_msg(vm, "fault", "%s: out of memory", fn);
    return 0;
  }
  for (int i = 0; i < l->len; i++) {
    Value e = l->items[i];
    if (e.tag != VAL_INT || e.i < 0 || e.i > 255) {
      vm_raise_msg(vm, "fault", "%s: element %d must be a byte 0..255", fn, i);
      free(buf);
      return 0;
    }
    buf[i] = (unsigned char)e.i;
  }
  *out = buf;
  *n = count;
  return 1;
}

static Value bin_bytes_list(VM *vm, const unsigned char *b, size_t n) {
  List *l = list_new(vm, n ? (int)n : 0);
  vm_push(vm, val_obj(l));
  /* b may be NULL for zero-filled buffers (bin_zeros) */
  for (size_t i = 0; i < n; i++) list_push_value(vm, l, val_int(b ? b[i] : 0));
  vm_pop(vm);
  return val_obj(l);
}

static int bin_host_le(void) {
  uint16_t x = 1;
  return *(unsigned char *)&x == 1;
}

static Value n_bin_open(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "bin_open", 0, "Text"); return val_nil(); }
  if (!arg_is(args, argc, 1, OBJ_STR)) { bad_arg(vm, "bin_open", 1, "Text"); return val_nil(); }
  char err[256];
  int h = bin_open(((Str *)args[0].o)->bytes, ((Str *)args[1].o)->bytes,
                   err, sizeof err);
  if (h < 0) {
    vm_raise_msg(vm, "io", "bin_open: %s", err);
    return val_nil();
  }
  return val_int(h);
}

static Value n_bin_close(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_close", 0, "Int"); return val_nil(); }
  if (!bin_valid((int)args[0].i, 0, 0)) {
    vm_raise_msg(vm, "fault", "bin_close: invalid or closed handle");
    return val_nil();
  }
  (void)bin_close((int)args[0].i);
  return val_nil();
}

static Value n_bin_size(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_size", 0, "Int"); return val_nil(); }
  long long sz;
  if (!bin_valid((int)args[0].i, 0, 0) || bin_size((int)args[0].i, &sz) != 0) {
    vm_raise_msg(vm, "io", "bin_size: invalid handle or I/O error");
    return val_nil();
  }
  return val_int(sz);
}

static Value n_bin_tell(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_tell", 0, "Int"); return val_nil(); }
  long long pos;
  if (!bin_valid((int)args[0].i, 0, 0) || bin_tell((int)args[0].i, &pos) != 0) {
    vm_raise_msg(vm, "io", "bin_tell: invalid handle or I/O error");
    return val_nil();
  }
  return val_int(pos);
}

static Value n_bin_seek(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_seek", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT) { bad_arg(vm, "bin_seek", 1, "Int"); return val_nil(); }
  if (!arg_is(args, argc, 2, OBJ_STR)) { bad_arg(vm, "bin_seek", 2, "Text"); return val_nil(); }
  const char *w = ((Str *)args[2].o)->bytes;
  int whence;
  if (strcmp(w, "start") == 0) whence = BIN_SEEK_START;
  else if (strcmp(w, "current") == 0) whence = BIN_SEEK_CURRENT;
  else if (strcmp(w, "end") == 0) whence = BIN_SEEK_END;
  else {
    vm_raise_msg(vm, "fault", "bin_seek: whence must be start|current|end");
    return val_nil();
  }
  if (!bin_valid((int)args[0].i, 0, 0) ||
      bin_seek((int)args[0].i, args[1].i, whence) != 0) {
    vm_raise_msg(vm, "io", "bin_seek: invalid handle or seek failed");
    return val_nil();
  }
  return val_nil();
}

static Value n_bin_read(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_read", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0 || args[1].i > BIN_MAX_READ) {
    vm_raise_msg(vm, "fault", "bin_read: count must be 0..%d", BIN_MAX_READ);
    return val_nil();
  }
  size_t n = (size_t)args[1].i;
  unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
  if (!buf) { vm_raise_msg(vm, "fault", "bin_read: out of memory"); return val_nil(); }
  long long got = 0;
  if (!bin_valid((int)args[0].i, 1, 0) ||
      bin_read((int)args[0].i, buf, n, &got) != 0) {
    free(buf);
    vm_raise_msg(vm, "io", "bin_read: invalid handle, not open for reading, or I/O error");
    return val_nil();
  }
  Value out = bin_bytes_list(vm, buf, (size_t)got);
  free(buf);
  return out;
}

static Value n_bin_read_at(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_read_at", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0) { bad_arg(vm, "bin_read_at", 1, "Int"); return val_nil(); }
  if (args[2].tag != VAL_INT || args[2].i < 0 || args[2].i > BIN_MAX_READ) {
    vm_raise_msg(vm, "fault", "bin_read_at: count must be 0..%d", BIN_MAX_READ);
    return val_nil();
  }
  size_t n = (size_t)args[2].i;
  unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
  if (!buf) { vm_raise_msg(vm, "fault", "bin_read_at: out of memory"); return val_nil(); }
  long long got = 0;
  if (!bin_valid((int)args[0].i, 1, 0) ||
      bin_read_at((int)args[0].i, args[1].i, buf, n, &got) != 0) {
    free(buf);
    vm_raise_msg(vm, "io", "bin_read_at: invalid handle or I/O error");
    return val_nil();
  }
  Value out = bin_bytes_list(vm, buf, (size_t)got);
  free(buf);
  return out;
}

static Value n_bin_write(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_write", 0, "Int"); return val_nil(); }
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_write", 1, args[1], &buf, &n)) return val_nil();
  long long wrote = 0;
  if (!bin_valid((int)args[0].i, 0, 1) ||
      bin_write((int)args[0].i, buf, n, &wrote) != 0) {
    free(buf);
    vm_raise_msg(vm, "io", "bin_write: invalid handle, not open for writing, or short write");
    return val_nil();
  }
  free(buf);
  return val_int(wrote);
}

static Value n_bin_write_at(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_write_at", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0) { bad_arg(vm, "bin_write_at", 1, "Int"); return val_nil(); }
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_write_at", 2, args[2], &buf, &n)) return val_nil();
  long long wrote = 0;
  if (!bin_valid((int)args[0].i, 0, 1) ||
      bin_write_at((int)args[0].i, args[1].i, buf, n, &wrote) != 0) {
    free(buf);
    vm_raise_msg(vm, "io", "bin_write_at: invalid handle, not open for writing, or short write");
    return val_nil();
  }
  free(buf);
  return val_int(wrote);
}

static Value n_bin_truncate(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_truncate", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[1].i < 0) { bad_arg(vm, "bin_truncate", 1, "Int"); return val_nil(); }
  if (!bin_valid((int)args[0].i, 0, 1) ||
      bin_truncate((int)args[0].i, args[1].i) != 0) {
    vm_raise_msg(vm, "io", "bin_truncate: invalid handle or truncate failed");
    return val_nil();
  }
  return val_nil();
}

static Value n_bin_flush(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_flush", 0, "Int"); return val_nil(); }
  if (!bin_valid((int)args[0].i, 0, 0) || bin_flush((int)args[0].i) != 0) {
    vm_raise_msg(vm, "io", "bin_flush: invalid handle or flush failed");
    return val_nil();
  }
  return val_nil();
}

static Value n_bin_sync(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_sync", 0, "Int"); return val_nil(); }
  if (!bin_valid((int)args[0].i, 0, 0) || bin_sync((int)args[0].i) != 0) {
    vm_raise_msg(vm, "io", "bin_sync: invalid handle or sync failed");
    return val_nil();
  }
  return val_nil();
}

static Value n_bin_encode_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "bin_encode_int", 0, "Int"); return val_nil(); }
  if (args[1].tag != VAL_INT || (args[1].i != 1 && args[1].i != 2 &&
                                 args[1].i != 4 && args[1].i != 8)) {
    vm_raise_msg(vm, "fault", "bin_encode_int: width must be 1, 2, 4 or 8");
    return val_nil();
  }
  if (args[2].tag != VAL_BOOL) { bad_arg(vm, "bin_encode_int", 2, "Bool"); return val_nil(); }
  if (args[3].tag != VAL_BOOL) { bad_arg(vm, "bin_encode_int", 3, "Bool"); return val_nil(); }
  int width = (int)args[1].i;
  int is_signed = args[2].b;
  int little = args[3].b;
  int64_t v = args[0].i;
  if (!is_signed) {
    if (v < 0) {
      vm_raise_msg(vm, "fault", "bin_encode_int: unsigned value must be >= 0");
      return val_nil();
    }
    if (width < 8) {
      uint64_t max = (width == 8) ? 0 : ((1ULL << (8 * width)) - 1ULL);
      if ((uint64_t)v > max) {
        vm_raise_msg(vm, "fault", "bin_encode_int: value %lld does not fit in %d unsigned byte(s)",
                     (long long)v, width);
        return val_nil();
      }
    }
  } else {
    int bits = 8 * width;
    if (width < 8) {
      int64_t min = -((int64_t)1 << (bits - 1));
      int64_t max = ((int64_t)1 << (bits - 1)) - 1;
      if (v < min || v > max) {
        vm_raise_msg(vm, "fault", "bin_encode_int: value %lld does not fit in %d signed byte(s)",
                     (long long)v, width);
        return val_nil();
      }
    }
  }
  uint64_t u = (uint64_t)v;
  unsigned char b[8];
  for (int i = 0; i < width; i++) b[i] = (unsigned char)((u >> (8 * i)) & 0xFFu);
  if (!little) {
    for (int i = 0; i < width / 2; i++) {
      unsigned char t = b[i]; b[i] = b[width - 1 - i]; b[width - 1 - i] = t;
    }
  }
  return bin_bytes_list(vm, b, (size_t)width);
}

static Value n_bin_decode_int(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_decode_int", 0, args[0], &buf, &n)) return val_nil();
  if (args[1].tag != VAL_INT || args[1].i < 0) { free(buf); bad_arg(vm, "bin_decode_int", 1, "Int"); return val_nil(); }
  if (args[2].tag != VAL_INT || (args[2].i != 1 && args[2].i != 2 &&
                                 args[2].i != 4 && args[2].i != 8)) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_decode_int: width must be 1, 2, 4 or 8");
    return val_nil();
  }
  if (args[3].tag != VAL_BOOL) { free(buf); bad_arg(vm, "bin_decode_int", 3, "Bool"); return val_nil(); }
  if (args[4].tag != VAL_BOOL) { free(buf); bad_arg(vm, "bin_decode_int", 4, "Bool"); return val_nil(); }
  int width = (int)args[2].i;
  int is_signed = args[3].b;
  int little = args[4].b;
  size_t off = (size_t)args[1].i;
  if (off + (size_t)width > n) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_decode_int: need %d byte(s) at offset %lld, have %zu",
                 width, (long long)args[1].i, n - (off > n ? n : off));
    return val_nil();
  }
  const unsigned char *p = buf + off;
  uint64_t u = 0;
  for (int i = 0; i < width; i++) {
    unsigned char byte = little ? p[i] : p[width - 1 - i];
    u |= (uint64_t)byte << (8 * i);
  }
  free(buf);
  if (is_signed && width < 8) {
    int bits = 8 * width;
    if (u & (1ULL << (bits - 1))) u |= ~0ULL << bits;
    return val_int((int64_t)u);
  }
  if (!is_signed && u > (uint64_t)INT64_MAX) {
    vm_raise_msg(vm, "fault", "bin_decode_int: value does not fit in Int");
    return val_nil();
  }
  return val_int((int64_t)u);
}

static Value n_bin_encode_float(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM && args[0].tag != VAL_INT) {
    bad_arg(vm, "bin_encode_float", 0, "Num");
    return val_nil();
  }
  if (args[1].tag != VAL_INT || (args[1].i != 4 && args[1].i != 8)) {
    vm_raise_msg(vm, "fault", "bin_encode_float: width must be 4 or 8");
    return val_nil();
  }
  if (args[2].tag != VAL_BOOL) { bad_arg(vm, "bin_encode_float", 2, "Bool"); return val_nil(); }
  double d = args[0].tag == VAL_NUM ? args[0].n : (double)args[0].i;
  int width = (int)args[1].i;
  int little = args[2].b;
  unsigned char b[8];
  if (width == 4) {
    float f = (float)d; /* documented: f32 precision/range follows IEEE 754 */
    uint32_t bits;
    memcpy(&bits, &f, 4);
    for (int i = 0; i < 4; i++) b[i] = (unsigned char)((bits >> (8 * i)) & 0xFFu);
    if (!little) { unsigned char t; t=b[0]; b[0]=b[3]; b[3]=t; t=b[1]; b[1]=b[2]; b[2]=t; }
  } else {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)((bits >> (8 * i)) & 0xFFu);
    if (!little) {
      for (int i = 0; i < 4; i++) { unsigned char t = b[i]; b[i] = b[7 - i]; b[7 - i] = t; }
    }
  }
  return bin_bytes_list(vm, b, (size_t)width);
}

static Value n_bin_decode_float(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_decode_float", 0, args[0], &buf, &n)) return val_nil();
  if (args[1].tag != VAL_INT || args[1].i < 0) { free(buf); bad_arg(vm, "bin_decode_float", 1, "Int"); return val_nil(); }
  if (args[2].tag != VAL_INT || (args[2].i != 4 && args[2].i != 8)) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_decode_float: width must be 4 or 8");
    return val_nil();
  }
  if (args[3].tag != VAL_BOOL) { free(buf); bad_arg(vm, "bin_decode_float", 3, "Bool"); return val_nil(); }
  int width = (int)args[2].i;
  int little = args[3].b;
  size_t off = (size_t)args[1].i;
  if (off + (size_t)width > n) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_decode_float: need %d byte(s) at offset, have %zu", width, n);
    return val_nil();
  }
  const unsigned char *p = buf + off;
  double d;
  if (width == 4) {
    uint32_t bits = 0;
    for (int i = 0; i < 4; i++) {
      unsigned char byte = little ? p[i] : p[3 - i];
      bits |= (uint32_t)byte << (8 * i);
    }
    float f;
    memcpy(&f, &bits, 4);
    d = (double)f;
  } else {
    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) {
      unsigned char byte = little ? p[i] : p[7 - i];
      bits |= (uint64_t)byte << (8 * i);
    }
    memcpy(&d, &bits, 8);
  }
  free(buf);
  (void)bin_host_le; /* host order is irrelevant: encode/decode are explicit */
  return val_num(d);
}

static Value n_bin_crc32(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_crc32", 0, args[0], &buf, &n)) return val_nil();
  uint32_t c = bin_crc32(buf, n);
  free(buf);
  return val_int((int64_t)c);
}

static Value n_bin_str_bytes(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "bin_str_bytes", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  return bin_bytes_list(vm, (const unsigned char *)s->bytes, (size_t)s->len);
}

/* Strict UTF-8: reject overlong forms, surrogates and > U+10FFFF. */
static int utf8_valid(const unsigned char *p, size_t n, size_t *bad_at) {
  size_t i = 0;
  while (i < n) {
    unsigned char c = p[i];
    size_t need;
    if (c < 0x80) { i++; continue; }
    else if (c >= 0xC2 && c <= 0xDF) need = 1;
    else if (c == 0xE0) need = 2;
    else if (c >= 0xE1 && c <= 0xEC) need = 2;
    else if (c == 0xED) need = 2;
    else if (c >= 0xEE && c <= 0xEF) need = 2;
    else if (c == 0xF0) need = 3;
    else if (c >= 0xF1 && c <= 0xF3) need = 3;
    else if (c == 0xF4) need = 3;
    else { *bad_at = i; return 0; }
    if (i + need >= n + 0 && i + need > n - 1) { *bad_at = i; return 0; }
    for (size_t k = 1; k <= need; k++) {
      if ((p[i + k] & 0xC0) != 0x80) { *bad_at = i; return 0; }
    }
    /* overlong / surrogate / range checks on the lead+cont bytes */
    if (c == 0xE0 && p[i + 1] < 0xA0) { *bad_at = i; return 0; }
    if (c == 0xED && p[i + 1] >= 0xA0) { *bad_at = i; return 0; }
    if (c == 0xF0 && p[i + 1] < 0x90) { *bad_at = i; return 0; }
    if (c == 0xF4 && p[i + 1] > 0x8F) { *bad_at = i; return 0; }
    i += need + 1;
  }
  return 1;
}

static Value n_bin_bytes_str(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_bytes_str", 0, args[0], &buf, &n)) return val_nil();
  size_t bad = 0;
  if (!utf8_valid(buf, n, &bad)) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_bytes_str: invalid UTF-8 at byte %zu", bad);
    return val_nil();
  }
  Str *s = str_new(vm, (char *)buf, (int)n);
  free(buf);
  return val_obj(s);
}

static Value n_bin_to_hex(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_to_hex", 0, args[0], &buf, &n)) return val_nil();
  static const char *hexd = "0123456789abcdef";
  /* build in malloc first: str_new copies `len` bytes, and reading
   * that many bytes from a short literal would overrun it */
  char *out = (char *)malloc(n ? n * 2 : 1);
  if (!out) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_to_hex: out of memory");
    return val_nil();
  }
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = hexd[buf[i] >> 4];
    out[2 * i + 1] = hexd[buf[i] & 0xF];
  }
  free(buf);
  Str *s = str_new(vm, out, (int)(n * 2));
  free(out);
  return val_obj(s);
}

static Value n_bin_from_hex(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "bin_from_hex", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  if (s->len % 2 != 0) {
    vm_raise_msg(vm, "fault", "bin_from_hex: odd-length hex string");
    return val_nil();
  }
  size_t n = (size_t)s->len / 2;
  unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
  if (!buf) { vm_raise_msg(vm, "fault", "bin_from_hex: out of memory"); return val_nil(); }
  for (size_t i = 0; i < n; i++) {
    int hi = -1, lo = -1;
    unsigned char a = (unsigned char)s->bytes[2 * i];
    unsigned char b = (unsigned char)s->bytes[2 * i + 1];
    if (a >= '0' && a <= '9') hi = a - '0';
    else if (a >= 'a' && a <= 'f') hi = a - 'a' + 10;
    else if (a >= 'A' && a <= 'F') hi = a - 'A' + 10;
    if (b >= '0' && b <= '9') lo = b - '0';
    else if (b >= 'a' && b <= 'f') lo = b - 'a' + 10;
    else if (b >= 'A' && b <= 'F') lo = b - 'A' + 10;
    if (hi < 0 || lo < 0) {
      free(buf);
      vm_raise_msg(vm, "fault", "bin_from_hex: invalid hex digit at position %zu", 2 * i);
      return val_nil();
    }
    buf[i] = (unsigned char)((hi << 4) | lo);
  }
  Value out = bin_bytes_list(vm, buf, n);
  free(buf);
  return out;
}


/* ---- binary buffers (spec 12.10) -------------------------------------- */

/* Element cap for managed buffers: 16M bytes ~= 256 MB of Value slots,
 * well below any plausible OOM that should be a controlled fault. */
#define BIN_MAX_ELEMS (16 * 1024 * 1024)

static Value n_bin_zeros(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT || args[0].i < 0 || args[0].i > BIN_MAX_ELEMS) {
    vm_raise_msg(vm, "fault", "bin_zeros: length must be 0..%d", BIN_MAX_ELEMS);
    return val_nil();
  }
  return bin_bytes_list(vm, NULL, (size_t)args[0].i);
}

static Value n_bin_slice(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_slice", 0, args[0], &buf, &n)) return val_nil();
  if (args[1].tag != VAL_INT || args[1].i < 0) { free(buf); bad_arg(vm, "bin_slice", 1, "Int"); return val_nil(); }
  if (args[2].tag != VAL_INT || args[2].i < 0 || args[2].i > BIN_MAX_ELEMS) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_slice: count must be 0..%d", BIN_MAX_ELEMS);
    return val_nil();
  }
  size_t at = (size_t)args[1].i, cnt = (size_t)args[2].i;
  if (at > n || cnt > n - at) {
    free(buf);
    vm_raise_msg(vm, "fault", "bin_slice: range [%zu, %zu) exceeds length %zu", at, at + cnt, n);
    return val_nil();
  }
  Value out = bin_bytes_list(vm, buf + at, cnt);
  free(buf);
  return out;
}

static Value n_bin_concat(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *a = NULL; size_t na = 0;
  if (!bin_list_bytes(vm, "bin_concat", 0, args[0], &a, &na)) return val_nil();
  unsigned char *b = NULL; size_t nb = 0;
  if (!bin_list_bytes(vm, "bin_concat", 1, args[1], &b, &nb)) { free(a); return val_nil(); }
  if (na + nb > BIN_MAX_ELEMS) {
    free(a); free(b);
    vm_raise_msg(vm, "fault", "bin_concat: result would exceed %d bytes", BIN_MAX_ELEMS);
    return val_nil();
  }
  unsigned char *m = (unsigned char *)malloc(na + nb ? na + nb : 1);
  if (!m) { free(a); free(b); vm_raise_msg(vm, "fault", "bin_concat: out of memory"); return val_nil(); }
  if (na) memcpy(m, a, na);
  if (nb) memcpy(m + na, b, nb);
  Value out = bin_bytes_list(vm, m, na + nb);
  free(a); free(b); free(m);
  return out;
}

/* append mutates and returns the same list (buffer semantics). */
static Value n_bin_append(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "bin_append", 0, "List[Int]"); return val_nil(); }
  List *l = (List *)args[0].o;
  if (args[1].tag != VAL_INT || args[1].i < 0 || args[1].i > 255) {
    vm_raise_msg(vm, "fault", "bin_append: byte must be 0..255");
    return val_nil();
  }
  if (l->len >= BIN_MAX_ELEMS) {
    vm_raise_msg(vm, "fault", "bin_append: buffer at %d-byte capacity limit", BIN_MAX_ELEMS);
    return val_nil();
  }
  for (int i = 0; i < l->len; i++) {
    Value e = l->items[i];
    if (e.tag != VAL_INT || e.i < 0 || e.i > 255) {
      vm_raise_msg(vm, "fault", "bin_append: element %d is not a byte 0..255", i);
      return val_nil();
    }
  }
  vm_push(vm, args[0]);
  list_push_value(vm, l, val_int(args[1].i));
  vm_pop(vm);
  return args[0];
}

static Value n_bin_copy(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "bin_copy", 0, args[0], &buf, &n)) return val_nil();
  Value out = bin_bytes_list(vm, buf, n);
  free(buf);
  return out;
}

static Value n_bin_equal(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *a = NULL; size_t na = 0;
  if (!bin_list_bytes(vm, "bin_equal", 0, args[0], &a, &na)) return val_nil();
  unsigned char *b = NULL; size_t nb = 0;
  if (!bin_list_bytes(vm, "bin_equal", 1, args[1], &b, &nb)) { free(a); return val_nil(); }
  int eq = (na == nb) && (na == 0 || memcmp(a, b, na) == 0);
  free(a); free(b);
  return val_bool(eq);
}

/* lexicographic: -1 / 0 / 1, shorter buffer is less on a common prefix */
static Value n_bin_compare(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *a = NULL; size_t na = 0;
  if (!bin_list_bytes(vm, "bin_compare", 0, args[0], &a, &na)) return val_nil();
  unsigned char *b = NULL; size_t nb = 0;
  if (!bin_list_bytes(vm, "bin_compare", 1, args[1], &b, &nb)) { free(a); return val_nil(); }
  size_t m = na < nb ? na : nb;
  int r = 0;
  if (m) r = memcmp(a, b, m);
  if (r == 0) r = (na > nb) - (na < nb);
  free(a); free(b);
  return val_int(r < 0 ? -1 : (r > 0 ? 1 : 0));
}

static Value n_b64_encode(VM *vm, Value *args, int argc) {
  (void)argc;
  unsigned char *buf = NULL; size_t n = 0;
  if (!bin_list_bytes(vm, "b64_encode", 0, args[0], &buf, &n)) return val_nil();
  char *out = NULL; size_t outn = 0;
  if (bin_b64_encode(buf, n, &out, &outn) != 0) {
    free(buf);
    vm_raise_msg(vm, "fault", "b64_encode: input exceeds %d bytes", BIN_B64_MAX_IN);
    return val_nil();
  }
  free(buf);
  Str *s = str_new(vm, out, (int)outn);
  free(out);
  return val_obj(s);
}

static Value n_b64_decode(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "b64_decode", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  char err[128];
  unsigned char *out = NULL; size_t outn = 0;
  if (bin_b64_decode(s->bytes, (size_t)s->len, &out, &outn, err, sizeof err) != 0) {
    vm_raise_msg(vm, "fault", "b64_decode: %s", err);
    return val_nil();
  }
  Value v = bin_bytes_list(vm, out, outn);
  free(out);
  return v;
}

static const NativeEntry TABLE[] = {
  /* prelude */
  {"print", n_print, 1},
  {"input", n_input, 1},
  {"len", n_len, 1},
  {"type_of", n_type_of, 1},
  {"to_text", n_to_text, 1},
  {"to_int", n_to_int, 1},
  {"to_num", n_to_num, 1},
  {"assert", n_assert, 2},
  /* conversion (spec 12.7) */
  {"expect_int", n_expect_int, 1}, {"expect_num", n_expect_num, 1},
  {"expect_text", n_expect_text, 1}, {"expect_bool", n_expect_bool, 1},
  {"expect_list", n_expect_list, 1}, {"expect_map", n_expect_map, 1}, {"expect_func", n_expect_func, 1},
  /* json (spec 12.8) */
  {"json_parse", n_json_parse, 1}, {"json_stringify", n_json_stringify, 1},
  {"json_stringify_pretty", n_json_stringify_pretty, 1},
  {"json_valid", n_json_valid, 1},
  {"tcp_listen", n_tcp_listen, 3}, {"tcp_connect", n_tcp_connect, 3},
  {"tcp_accept", n_tcp_accept, 2}, {"tcp_send", n_tcp_send, 2},
  {"tcp_recv", n_tcp_recv, 3}, {"tcp_close", n_tcp_close, 1},
  {"tcp_set_timeout", n_tcp_set_timeout, 2},
  {"tcp_local_port", n_tcp_local_port, 1},
  {"http_request", n_http_request, 5},
  {"fs_size", n_fs_size, 1}, {"fs_mtime", n_fs_mtime, 1},
  {"fs_copy", n_fs_copy, 2}, {"fs_move", n_fs_move, 2},
  {"fs_rmdir", n_fs_rmdir, 1}, {"fs_remove_all", n_fs_remove_all, 1},
  {"fs_join", n_fs_join, 2}, {"fs_normalize", n_fs_normalize, 1},
  {"fs_temp_file", n_fs_temp_file, 0}, {"fs_temp_dir", n_fs_temp_dir, 0},
  {"fs_cwd", n_fs_cwd, 0}, {"fs_is_symlink", n_fs_is_symlink, 1},
  {"fs_env_get", n_fs_env_get, 1}, {"fs_env_set", n_fs_env_set, 2},
  {"fs_lock", n_fs_lock, 2}, {"fs_unlock", n_fs_unlock, 1},
  /* math */
  {"sqrt", n_sqrt, 1}, {"sin", n_sin, 1}, {"cos", n_cos, 1}, {"tan", n_tan, 1},
  {"exp", n_exp, 1}, {"log", n_log, 1}, {"pow", n_pow, 2}, {"atan2", n_atan2, 2},
  {"abs_num", n_abs_num, 1}, {"iabs", n_abs_int, 1},
  {"floor", n_floor, 1}, {"ceil", n_ceil, 1}, {"round", n_round, 1},
  {"trunc", n_trunc, 1}, {"min_num", n_min_num, 2}, {"max_num", n_max_num, 2},
  /* strings */
  {"str_length", n_str_length, 1}, {"str_slice", n_str_slice, 3},
  {"str_find", n_str_find, 2}, {"str_replace", n_str_replace, 3},
  {"str_split", n_str_split, 2}, {"str_upper", n_str_upper, 1},
  {"str_lower", n_str_lower, 1}, {"str_trim", n_str_trim, 1},
  {"str_starts_with", n_str_starts_with, 2}, {"str_ends_with", n_str_ends_with, 2},
  {"str_join", n_str_join, 2}, {"str_repeat", n_str_repeat, 2},
  {"chr", n_chr, 1}, {"ord", n_ord, 1},
  /* collections */
  {"list_push", n_list_push, 2}, {"list_pop", n_list_pop, 1},
  {"list_insert", n_list_insert, 3}, {"list_remove_at", n_list_remove_at, 2},
  {"list_index_of", n_list_index_of, 2},
  {"map_keys", n_map_keys, 1}, {"map_values", n_map_values, 1},
  {"map_has", n_map_has, 2}, {"map_remove", n_map_remove, 2},
  {"cmp", n_cmp, 2}, {"eq", n_eq, 2},
  /* io / files / time */
  {"read_line", n_read_line, 0}, {"exit", n_exit, 1},
  {"read_file", n_read_file, 1}, {"write_file", n_write_file, 2},
  {"append_file", n_append_file, 2},
  {"fs_exists", n_fs_exists, 1}, {"fs_remove", n_fs_remove, 1},
  {"fs_mkdir", n_fs_mkdir, 1}, {"fs_is_file", n_fs_is_file, 1},
  {"fs_is_dir", n_fs_is_dir, 1}, {"fs_list", n_fs_list, 1},
  {"now_ms", n_now_ms, 0}, {"clock_s", n_clock_s, 0},
  {"sleep_ms", n_sleep_ms, 1}, {"date_map", n_date_map, 0},
  /* binary I/O (spec 12.10) */
  {"bin_open", n_bin_open, 2}, {"bin_close", n_bin_close, 1},
  {"bin_size", n_bin_size, 1}, {"bin_tell", n_bin_tell, 1},
  {"bin_seek", n_bin_seek, 3}, {"bin_read", n_bin_read, 2},
  {"bin_read_at", n_bin_read_at, 3}, {"bin_write", n_bin_write, 2},
  {"bin_write_at", n_bin_write_at, 3}, {"bin_truncate", n_bin_truncate, 2},
  {"bin_flush", n_bin_flush, 1}, {"bin_sync", n_bin_sync, 1},
  {"bin_encode_int", n_bin_encode_int, 4}, {"bin_decode_int", n_bin_decode_int, 5},
  {"bin_encode_float", n_bin_encode_float, 3}, {"bin_decode_float", n_bin_decode_float, 4},
  {"bin_crc32", n_bin_crc32, 1}, {"bin_str_bytes", n_bin_str_bytes, 1},
  {"bin_bytes_str", n_bin_bytes_str, 1}, {"bin_to_hex", n_bin_to_hex, 1},
  {"bin_from_hex", n_bin_from_hex, 1},
  {"bin_zeros", n_bin_zeros, 1}, {"bin_slice", n_bin_slice, 3},
  {"bin_concat", n_bin_concat, 2}, {"bin_append", n_bin_append, 2},
  {"bin_copy", n_bin_copy, 1}, {"bin_equal", n_bin_equal, 2},
  {"bin_compare", n_bin_compare, 2},
  {"b64_encode", n_b64_encode, 1}, {"b64_decode", n_b64_decode, 1},
  {NULL, NULL, 0}
};

const NativeEntry *native_find(const char *name) {
  for (int i = 0; TABLE[i].name; i++)
    if (strcmp(TABLE[i].name, name) == 0) return &TABLE[i];
  return NULL;
}

const NativeEntry *native_table(int *count) {
  int n = 0;
  while (TABLE[n].name) n++;
  if (count) *count = n;
  return TABLE;
}
