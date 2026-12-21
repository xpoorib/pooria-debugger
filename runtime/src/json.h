#ifndef POR_JSON_H
#define POR_JSON_H
/* Minimal DOM JSON reader/writer for manifests, lockfiles and registry
 * metadata. Depth-limited parsing (adversarial input safe), strict about
 * syntax, forgiving about nothing else. */

#include <stddef.h>

typedef enum {
  JSON_NULL,
  JSON_BOOL,
  JSON_NUM,
  JSON_STR,
  JSON_ARR,
  JSON_OBJ
} JsonKind;

typedef struct Json Json;
struct Json {
  JsonKind kind;
  union {
    int b;
    double num;
    char *str; /* owned, NUL-terminated */
    struct { Json **items; int len, cap; } arr;
    struct { char **keys; Json **vals; int len, cap; } obj;
  } u;
};

/* Parse [text, len). On error returns NULL and writes a message into err
 * (if err != NULL). The result must be released with json_free(). */
Json *json_parse(const char *text, size_t len, char *err, size_t errsz);
void json_free(Json *j);

Json *json_new(JsonKind kind);
Json *json_str(const char *s);
Json *json_num(double n);
Json *json_bool(int b);
Json *json_obj(void);
Json *json_arr(void);

Json *json_obj_get(const Json *o, const char *key); /* NULL if absent */
void json_obj_set(Json *o, const char *key, Json *v); /* takes ownership */
void json_arr_push(Json *a, Json *v);                 /* takes ownership */
int json_obj_has(const Json *o, const char *key);

/* Convenience getters with defaults (return def when missing/wrong type). */
const char *json_get_str(const Json *j, const char *key, const char *def);
double json_get_num(const Json *j, const char *key, double def);
int json_get_bool(const Json *j, const char *key, int def);

/* Serialize. pretty=1 -> 2-space indented. malloc'd, caller frees. */
char *json_dump(const Json *j, int pretty);

#endif
