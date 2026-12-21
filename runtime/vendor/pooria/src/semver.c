#include "semver.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *parse_num(const char *p, int *out) {
  if (!isdigit((unsigned char)*p)) return NULL;
  long v = 0;
  while (isdigit((unsigned char)*p)) {
    v = v * 10 + (*p - '0');
    if (v > 1000000) return NULL; /* absurd component */
    p++;
  }
  *out = (int)v;
  return p;
}

int semver_parse(const char *s, SemVer *out) {
  if (!s || !*s) return -1;
  const char *p = s;
  int maj, min, pat;
  p = parse_num(p, &maj);
  if (!p || *p != '.') return -1;
  p = parse_num(p + 1, &min);
  if (!p || *p != '.') return -1;
  p = parse_num(p + 1, &pat);
  if (!p) return -1;
  out->major = maj;
  out->minor = min;
  out->patch = pat;
  out->pre[0] = 0;
  if (*p == '-' || *p == '+') {
    int is_pre = (*p == '-');
    p++;
    const char *start = p;
    while (*p && *p != '+' && *p != ' ' && *p != ',' && *p != '/' && *p != '<' &&
           *p != '>' && *p != '=' && *p != '~' && *p != '^')
      p++;
    if (is_pre) {
      size_t n = (size_t)(p - start);
      if (n == 0 || n >= sizeof out->pre) return -1;
      /* prerelease must be dot-separated identifiers of [0-9A-Za-z-] */
      const char *q = start;
      int idlen = 0;
      for (; q < start + n; q++) {
        char c = *q;
        if (c == '.') {
          if (idlen == 0) return -1;
          idlen = 0;
        } else if (isalnum((unsigned char)c) || c == '-') {
          idlen++;
        } else {
          return -1;
        }
      }
      if (idlen == 0) return -1;
      memcpy(out->pre, start, n);
      out->pre[n] = 0;
    } else {
      /* build metadata: validate charset but ignore */
      const char *q = start;
      int ok = 0;
      for (; q < p; q++) {
        char c = *q;
        if (isalnum((unsigned char)c) || c == '.' || c == '-') ok = 1;
        else return -1;
      }
      if (!ok) return -1;
    }
    if (*p == '+') { /* version had -pre+build */
      p++;
      while (*p && *p != ' ' && *p != ',' && *p != '<' && *p != '>' && *p != '=') p++;
    }
  }
  return (*p == 0) ? 0 : -1;
}

static int cmp_int(int a, int b) { return a < b ? -1 : (a > b ? 1 : 0); }

/* numeric identifier < alphanumeric identifier; else strcmp */
static int pre_cmp(const char *a, const char *b) {
  if (!*a && !*b) return 0;
  if (!*a) return 1;  /* no prerelease > prerelease */
  if (!*b) return -1;
  const char *pa = a, *pb = b;
  while (*pa || *pb) {
    const char *ea = pa, *eb = pb;
    while (*ea && *ea != '.') ea++;
    while (*eb && *eb != '.') eb++;
    size_t la = (size_t)(ea - pa), lb = (size_t)(eb - pb);
    int da = 1, db = 1;
    for (size_t i = 0; i < la; i++) if (!isdigit((unsigned char)pa[i])) da = 0;
    for (size_t i = 0; i < lb; i++) if (!isdigit((unsigned char)pb[i])) db = 0;
    int r;
    if (da && db) {
      /* compare as integers (leading zeros: shorter string wins per spec) */
      if (la != lb) r = la < lb ? -1 : 1;
      else r = memcmp(pa, pb, la);
    } else if (da != db) {
      r = da ? -1 : 1; /* numeric < alphanumeric */
    } else {
      size_t n = la < lb ? la : lb;
      r = memcmp(pa, pb, n);
      if (r == 0) r = la < lb ? -1 : (la > lb ? 1 : 0);
    }
    if (r != 0) return r;
    pa = (*ea == '.') ? ea + 1 : ea;
    pb = (*eb == '.') ? eb + 1 : eb;
    if (!*pa && !*pb) break;
    if (!*pa) return -1; /* fewer identifiers < more */
    if (!*pb) return 1;
  }
  return 0;
}

int semver_cmp(const SemVer *a, const SemVer *b) {
  int r = cmp_int(a->major, b->major);
  if (r) return r;
  r = cmp_int(a->minor, b->minor);
  if (r) return r;
  r = cmp_int(a->patch, b->patch);
  if (r) return r;
  return pre_cmp(a->pre, b->pre);
}

/* ---- range matching ---------------------------------------------------- */

typedef struct {
  int op;          /* '=', '>', '<', 'G' (>=), 'L' (<=) ; '*' = any */
  SemVer v;
  int has_v;
  int caret, tilde;
} Cmp;

static int parse_comparator(const char *s, size_t len, Cmp *out, char *err, size_t errsz);
static int cmp_match(const Cmp *c, const SemVer *v, int *saw_pre_base);

static int match_clause(const char *clause, const SemVer *ver, int *pre_ok) {
  /* clause = whitespace/comma-separated comparators, all must match */
  const char *p = clause;
  int any = 0;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    if (!*p) break;
    const char *start = p;
    while (*p && *p != ' ' && *p != '\t' && *p != ',') p++;
    Cmp c;
    char tmperr[128];
    if (parse_comparator(start, (size_t)(p - start), &c, tmperr, sizeof tmperr) != 0)
      return 0; /* invalid comparator never matches (caller pre-validates) */
    int dummy = 0;
    if (!cmp_match(&c, ver, &dummy)) return 0;
    any = 1;
  }
  (void)pre_ok;
  return any;
}

static int parse_comparator(const char *s, size_t len, Cmp *out, char *err, size_t errsz) {
  memset(out, 0, sizeof *out);
  if (len == 0) { if (err) snprintf(err, errsz, "empty comparator"); return -1; }
  char buf[128];
  if (len >= sizeof buf) { if (err) snprintf(err, errsz, "comparator too long"); return -1; }
  memcpy(buf, s, len);
  buf[len] = 0;

  if (strcmp(buf, "*") == 0) { out->op = '*'; return 0; }

  out->op = '=';
  const char *vp = buf;
  if (vp[0] == '>' || vp[0] == '<') {
    out->op = (vp[1] == '=') ? (vp[0] == '>' ? 'G' : 'L') : vp[0];
    vp += (vp[1] == '=') ? 2 : 1;
  } else if (vp[0] == '=') {
    vp++;
  } else if (vp[0] == '^') {
    out->caret = 1;
    out->op = 'G';
    vp++;
  } else if (vp[0] == '~') {
    out->tilde = 1;
    out->op = 'G';
    vp++;
  }
  if (!*vp) { if (err) snprintf(err, errsz, "missing version after operator"); return -1; }

  /* parse partial version: N(.N(.N(-pre)?)?)? */
  int maj = 0, min = 0, pat = 0;
  int have_min = 0, have_pat = 0;
  const char *p = vp;
  if (!isdigit((unsigned char)*p)) { if (err) snprintf(err, errsz, "expected digit in '%s'", buf); return -1; }
  maj = (int)strtol(p, (char **)&p, 10);
  if (*p == '.') {
    if (!isdigit((unsigned char)p[1])) { if (err) snprintf(err, errsz, "bad version '%s'", buf); return -1; }
    min = (int)strtol(p + 1, (char **)&p, 10);
    have_min = 1;
    if (*p == '.') {
      if (!isdigit((unsigned char)p[1])) { if (err) snprintf(err, errsz, "bad version '%s'", buf); return -1; }
      pat = (int)strtol(p + 1, (char **)&p, 10);
      have_pat = 1;
    }
  }
  out->v.major = maj;
  out->v.minor = have_min ? min : 0;
  out->v.patch = have_pat ? pat : 0;
  out->v.pre[0] = 0;
  if (*p == '-') {
    p++;
    const char *start = p;
    while (*p && *p != '+' && *p != ' ' && *p != ',' && *p != '<' && *p != '>' &&
           *p != '=' && *p != '~' && *p != '^' && *p != '/')
      p++;
    size_t n = (size_t)(p - start);
    if (n == 0 || n >= sizeof out->v.pre) {
      if (err) snprintf(err, errsz, "bad prerelease in '%s'", buf);
      return -1;
    }
    memcpy(out->v.pre, start, n);
    out->v.pre[n] = 0;
  }
  if (*p == '+') { /* build metadata */
    while (*p && *p != ' ' && *p != ',' && *p != '<' && *p != '>' && *p != '=') p++;
  }
  if (*p) { if (err) snprintf(err, errsz, "trailing junk in '%s'", buf); return -1; }

  /* partial versions and ^/~ become ranges */
  if (out->caret || out->tilde) {
    /* keep op '>' style: match() expands via special flags */
  } else if (!have_min) {
    out->caret = 0; out->tilde = 0;
    out->op = 'R'; /* bare major: >=X.0.0 <(X+1).0.0 */
  } else if (!have_pat) {
    out->op = 'T'; /* bare minor: >=X.Y.0 <X.(Y+1).0 */
  }
  out->has_v = 1;
  return 0;
}

static void caret_upper(const SemVer *v, SemVer *up) {
  *up = *v;
  up->pre[0] = 0;
  if (v->major > 0) { up->major = v->major + 1; up->minor = 0; up->patch = 0; }
  else if (v->minor > 0) { up->major = 0; up->minor = v->minor + 1; up->patch = 0; }
  else { up->major = 0; up->minor = 0; up->patch = v->patch + 1; }
}

static void tilde_upper(const SemVer *v, SemVer *up) {
  *up = *v;
  up->pre[0] = 0;
  up->minor = v->minor + 1;
  up->patch = 0;
}

static int cmp_match(const Cmp *c, const SemVer *v, int *pre_base) {
  if (c->op == '*') return 1;
  int r = semver_cmp(v, &c->v);

  /* prerelease gating: a prerelease version only satisfies comparators
   * whose own version has the same X.Y.Z base and a prerelease, or an
   * exact '=' comparison. */
  if (v->pre[0]) {
    int same_base = (v->major == c->v.major && v->minor == c->v.minor &&
                     v->patch == c->v.patch);
    int exact_eq = (c->op == '=' && r == 0);
    if (!(exact_eq || (same_base && c->v.pre[0]))) return 0;
    if (pre_base) *pre_base = 1;
  }

  /* ^ and ~ carry op 'G' (>=) plus their own upper bound: apply BOTH.
   * (checked before the switch, which would otherwise return on 'G') */
  if (c->caret || c->tilde) {
    if (r < 0) return 0;
    SemVer up;
    if (c->caret)
      caret_upper(&c->v, &up);
    else
      tilde_upper(&c->v, &up);
    return semver_cmp(v, &up) < 0;
  }

  switch (c->op) {
    case '=': return r == 0;
    case '>': return r > 0;
    case '<': return r < 0;
    case 'G': return r >= 0;
    case 'L': return r <= 0;
    case 'R': { /* >=base <(major+1).0.0 */
      if (r < 0) return 0;
      return v->major == c->v.major;
    }
    case 'T': { /* >=base <minor+1 */
      if (r < 0) return 0;
      return v->major == c->v.major && v->minor == c->v.minor;
    }
    default: return 0;
  }
}

/* Split a range into clauses on "||"; calls visit(clause, ud).
 * Returns -1 on allocation failure. */
static int each_clause(const char *range,
                       int (*visit)(const char *clause, void *ud), void *ud) {
  const char *s = range;
  for (;;) {
    const char *sep = strstr(s, "||");
    size_t n = sep ? (size_t)(sep - s) : strlen(s);
    char *clause = malloc(n + 1);
    if (!clause) return -1;
    memcpy(clause, s, n);
    clause[n] = 0;
    char *st = clause;
    while (*st == ' ' || *st == '\t') st++;
    size_t ln = strlen(st);
    while (ln && (st[ln - 1] == ' ' || st[ln - 1] == '\t')) st[--ln] = 0;
    int rc = visit(st, ud);
    free(clause);
    if (rc) return rc; /* nonzero = stop */
    if (!sep) break;
    s = sep + 2;
  }
  return 0;
}

typedef struct { const SemVer *ver; int matched; } MatchUd;

static int visit_match(const char *clause, void *ud) {
  MatchUd *m = ud;
  int ok;
  if (strcmp(clause, "*") == 0) {
    /* '*' matches any release; prereleases need an explicit comparator */
    ok = !m->ver->pre[0];
  } else if (*clause == 0) {
    ok = 0; /* empty clause (e.g. "1.0.0||") never matches */
  } else {
    ok = match_clause(clause, m->ver, NULL);
  }
  if (ok) {
    m->matched = 1;
    return 1; /* short-circuit */
  }
  return 0;
}

int ver_range_match(const char *range, const char *version) {
  SemVer ver;
  if (!range || semver_parse(version, &ver) != 0) return 0;
  /* empty/whitespace range = any release (prereleases still gated) */
  const char *q = range;
  while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
  if (!*q) return !ver.pre[0];
  MatchUd m;
  m.ver = &ver;
  m.matched = 0;
  if (each_clause(range, visit_match, &m) < 0) return 0;
  return m.matched;
}

typedef struct { int bad; char *why; size_t whysz; } ValidUd;

static int visit_valid(const char *clause, void *ud) {
  ValidUd *v = ud;
  if (*clause == 0) {
    if (v->why && v->whysz) snprintf(v->why, v->whysz, "empty range clause");
    v->bad = 1;
    return 1;
  }
  const char *p = clause;
  int seen = 0;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    if (!*p) break;
    const char *start = p;
    while (*p && *p != ' ' && *p != '\t' && *p != ',') p++;
    Cmp c;
    if (parse_comparator(start, (size_t)(p - start), &c, v->why, v->whysz) != 0) {
      v->bad = 1;
      return 1;
    }
    seen = 1;
  }
  if (!seen) {
    if (v->why && v->whysz) snprintf(v->why, v->whysz, "empty range clause");
    v->bad = 1;
    return 1;
  }
  return 0;
}

int ver_range_valid(const char *range, char *err, size_t errsz) {
  if (err && errsz) err[0] = 0;
  if (!range) {
    if (err && errsz) snprintf(err, errsz, "null range");
    return -1;
  }
  while (*range == ' ' || *range == '\t') range++;
  if (*range == 0 || strcmp(range, "*") == 0) return 0;
  ValidUd v;
  v.bad = 0;
  v.why = err;
  v.whysz = errsz;
  if (each_clause(range, visit_valid, &v) < 0) return -1;
  return v.bad ? -1 : 0;
}
