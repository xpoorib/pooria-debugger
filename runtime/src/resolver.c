#include "resolver.h"
#include "common.h"
#include "semver.h"

#include <stdio.h>

#define MAX_WORK 20000

/* resolve_node results */
#define RES_OK   0   /* whole graph resolved */
#define RES_FAIL 1   /* this node has no viable candidate: parent backtracks */
#define RES_ERR  (-1) /* hard error (fetch/limit): abort with err */

typedef struct {
  char *range;
  char *by; /* who required it: package name or "<project>" */
} Constraint;

typedef struct {
  char *name;
  Constraint *cons;
  int ncons, ccons;
  RegVersionList vers; /* loaded lazily, sorted newest-first */
  int loaded;
  int chosen;          /* index into vers.items, -1 = none */
} RNode;

typedef struct {
  const ResolveInput *in;
  RNode *nodes;
  int nnodes, cnodes;
  int work;
  int fail_depth;      /* shallowest recorded failure wins */
  char fail_msg[640];
  int compat_skips;
} RState;

static RNode *node_find(RState *st, const char *name) {
  for (int i = 0; i < st->nnodes; i++)
    if (strcmp(st->nodes[i].name, name) == 0) return &st->nodes[i];
  return NULL;
}

static RNode *node_get(RState *st, const char *name) {
  RNode *hit = node_find(st, name);
  if (hit) return hit;
  if (st->nnodes == st->cnodes) {
    st->cnodes = st->cnodes ? st->cnodes * 2 : 8;
    st->nodes = por_realloc(st->nodes, sizeof(RNode) * (size_t)st->cnodes);
  }
  RNode *n = &st->nodes[st->nnodes++];
  memset(n, 0, sizeof *n);
  n->name = por_strdup(name);
  n->chosen = -1;
  return n;
}

static void node_add_constraint(RNode *n, const char *range,
                                const char *by) {
  if (n->ncons == n->ccons) {
    n->ccons = n->ccons ? n->ccons * 2 : 4;
    n->cons = por_realloc(n->cons, sizeof(Constraint) * (size_t)n->ccons);
  }
  n->cons[n->ncons].range = por_strdup(range);
  n->cons[n->ncons].by = por_strdup(by);
  n->ncons++;
}

/* Keep the shallowest (closest to the root) failure: it is the most
 * actionable report for the user. */
static void record_msg(RState *st, int depth, const char *msg) {
  if (st->fail_msg[0] && depth > st->fail_depth) return;
  if (depth < st->fail_depth) st->fail_msg[0] = 0;
  st->fail_depth = depth;
  snprintf(st->fail_msg, sizeof st->fail_msg, "%s", msg);
}

static void record_constraints_failure(RState *st, RNode *n, int depth) {
  Buf b;
  buf_init(&b);
  buf_printf(&b, "cannot resolve '%s' — no published version matches:", n->name);
  for (int i = 0; i < n->ncons; i++)
    buf_printf(&b, "\n  %s (required by %s)", n->cons[i].range, n->cons[i].by);
  if (st->compat_skips)
    buf_printf(&b,
               "\n  (%d candidate version(s) skipped: package requires a different pooria compiler)",
               st->compat_skips);
  char msg[640];
  snprintf(msg, sizeof msg, "%s", b.data ? b.data : "");
  buf_free(&b);
  record_msg(st, depth, msg);
}

/* newest first; ties broken by string order so the result never depends
 * on registry file ordering */
static int cmp_ver_desc(const void *a, const void *b) {
  const RegVersion *x = a, *y = b;
  SemVer sx, sy;
  int px = semver_parse(x->version, &sx);
  int py = semver_parse(y->version, &sy);
  if (px != 0 || py != 0) return py - px; /* invalid sorts last */
  int c = semver_cmp(&sx, &sy);
  if (c != 0) return -c;
  return strcmp(x->version, y->version);
}

static int load_versions(RState *st, RNode *n, char *err, size_t errsz) {
  if (n->loaded) return 0;
  if (st->in->get_versions(st->in->ud, n->name, &n->vers, err, errsz) != 0)
    return -1;
  if (n->vers.n > 1)
    qsort(n->vers.items, (size_t)n->vers.n, sizeof(RegVersion), cmp_ver_desc);
  n->loaded = 1;
  return 0;
}

static int matches_all(RNode *n, const RegVersion *v) {
  for (int i = 0; i < n->ncons; i++)
    if (!ver_range_match(n->cons[i].range, v->version)) return 0;
  return 1;
}

static int version_compatible(const RegVersion *v) {
  if (!v->pooria || !*v->pooria) return 1;
  return ver_range_match(v->pooria, POR_VERSION) ? 1 : 0;
}

/* names sorted alphabetically: pick the first unchosen node */
static RNode *next_unresolved(RState *st) {
  RNode *best = NULL;
  for (int i = 0; i < st->nnodes; i++) {
    RNode *n = &st->nodes[i];
    if (n->chosen >= 0) continue;
    if (!best || strcmp(n->name, best->name) < 0) best = n;
  }
  return best;
}

/* Snapshot of every pre-existing node's constraint count, so candidate
 * attempts can be undone without touching nodes created during the attempt. */
typedef struct {
  int nnodes;
  int *ncons;
} Snap;

static void snap_take(RState *st, Snap *s) {
  s->nnodes = st->nnodes;
  s->ncons = por_alloc(sizeof(int) * (size_t)(st->nnodes ? st->nnodes : 1));
  for (int i = 0; i < st->nnodes; i++) s->ncons[i] = st->nodes[i].ncons;
}

static void snap_undo(RState *st, Snap *s, RNode *self, int chosen_before) {
  /* drop nodes created during the attempt */
  for (int i = s->nnodes; i < st->nnodes; i++) {
    RNode *x = &st->nodes[i];
    for (int c = 0; c < x->ncons; c++) {
      free(x->cons[c].range);
      free(x->cons[c].by);
    }
    free(x->cons);
    free(x->name);
    if (x->loaded) reg_versions_free(&x->vers);
    memset(x, 0, sizeof *x);
  }
  st->nnodes = s->nnodes;
  /* truncate constraints appended to pre-existing nodes */
  for (int i = 0; i < s->nnodes; i++) {
    RNode *x = &st->nodes[i];
    for (int c = s->ncons[i]; c < x->ncons; c++) {
      free(x->cons[c].range);
      free(x->cons[c].by);
    }
    x->ncons = s->ncons[i];
  }
  self->chosen = chosen_before;
  free(s->ncons);
}

static int resolve_node(RState *st, int depth, char *err, size_t errsz);

static int resolve_node(RState *st, int depth, char *err, size_t errsz) {
  RNode *n = next_unresolved(st);
  if (!n) return RES_OK;
  if (++st->work > MAX_WORK) {
    snprintf(err, errsz, "dependency resolution gave up (work limit %d)", MAX_WORK);
    return RES_ERR;
  }
  if (load_versions(st, n, err, errsz) != 0) return RES_ERR;
  if (n->vers.n == 0) {
    char msg[160];
    snprintf(msg, sizeof msg, "cannot resolve '%s': no versions published", n->name);
    record_msg(st, depth, msg);
    if (depth == 0) {
      snprintf(err, errsz, "%s", msg);
      return RES_ERR;
    }
    return RES_FAIL;
  }

  /* candidate order: pinned version first (if still published), then the
   * newest-first order produced by reg_versions_parse */
  int pin_idx = -1;
  if (st->in->pins) {
    const LockPkg *pin = lockfile_get(st->in->pins, n->name);
    if (pin)
      for (int i = 0; i < n->vers.n; i++)
        if (strcmp(n->vers.items[i].version, pin->version) == 0) {
          pin_idx = i;
          break;
        }
  }

  int matched_any = 0;
  for (int attempt = 0; attempt < n->vers.n; attempt++) {
    int idx = attempt;
    if (pin_idx >= 0) {
      if (attempt == 0) idx = pin_idx;
      else {
        idx = attempt;
        if (idx == pin_idx) continue; /* already tried first */
      }
    }
    RegVersion *v = &n->vers.items[idx];
    if (v->yanked) continue;
    if (!matches_all(n, v)) continue;
    if (!version_compatible(v)) {
      st->compat_skips++;
      continue;
    }
    if (++st->work > MAX_WORK) {
      snprintf(err, errsz, "dependency resolution gave up (work limit %d)",
               MAX_WORK);
      return RES_ERR;
    }

    int chosen_before = n->chosen;
    Snap snap;
    snap_take(st, &snap);
    n->chosen = idx;
    matched_any = 1;

    int ok = 1;
    char conflict[400];
    conflict[0] = 0;
    for (int d = 0; d < v->ndeps && ok; d++) {
      RNode *dn = node_get(st, v->dep_names[d]);
      if (dn->chosen >= 0) {
        RegVersion *have = &dn->vers.items[dn->chosen];
        if (!ver_range_match(v->dep_ranges[d], have->version)) {
          ok = 0;
          snprintf(conflict, sizeof conflict,
                   "version conflict for '%s': %s requires %s, but %s@%s is already resolved (via %s)",
                   v->dep_names[d], n->name, v->dep_ranges[d],
                   v->dep_names[d], have->version, dn->ncons ? dn->cons[0].by : "?");
        }
      } else {
        node_add_constraint(dn, v->dep_ranges[d], n->name);
      }
    }

    if (!ok) {
      /* this candidate clashes with an already-resolved dependency:
       * undo it and keep looking; report the clash if nothing else works */
      snap_undo(st, &snap, n, chosen_before);
      record_msg(st, depth, conflict);
      continue;
    }

    int r = resolve_node(st, depth + 1, err, errsz);
    if (r == RES_OK) {
      free(snap.ncons);
      return RES_OK;
    }
    snap_undo(st, &snap, n, chosen_before);
    if (r == RES_ERR) return RES_ERR;
    /* a failed SUBTREE is not this node's fault: never overwrite deeper
     * messages with a shallow "no version matches" */
  }

  /* no candidate ever satisfied this node's own constraints */
  if (!matched_any) record_constraints_failure(st, n, depth);

  /* candidates exhausted */
  if (depth == 0) {
    snprintf(err, errsz, "%s",
             st->fail_msg[0] ? st->fail_msg : "dependency resolution failed");
    return RES_ERR;
  }
  return RES_FAIL;
}

/* ---- cycle detection ---------------------------------------------------- */

static int cycle_check(RState *st, const char *name, const char **path,
                       int path_len, char *err, size_t errsz) {
  for (int i = 0; i < path_len; i++) {
    if (strcmp(path[i], name) == 0) {
      Buf b;
      buf_init(&b);
      for (int k = 0; k < path_len; k++) buf_printf(&b, "%s -> ", path[k]);
      buf_printf(&b, "%s", name);
      snprintf(err, errsz, "dependency cycle: %s", b.data ? b.data : "");
      buf_free(&b);
      return -1;
    }
  }
  RNode *n = node_find(st, name);
  if (!n || n->chosen < 0) return 0;
  if (path_len >= 256) return 0; /* cannot recurse forever: bounded by work cap */
  path[path_len] = name;
  RegVersion *v = &n->vers.items[n->chosen];
  for (int i = 0; i < v->ndeps; i++)
    if (cycle_check(st, v->dep_names[i], path, path_len + 1, err, errsz) != 0)
      return -1;
  return 0;
}

/* ---- public API --------------------------------------------------------- */

void resolve_result_free(ResolveResult *r) {
  for (int i = 0; i < r->n; i++) {
    ResolveEntry *e = &r->items[i];
    free(e->name);
    free(e->version);
    free(e->sha256);
    free(e->artifact);
    free(e->repository);
    for (int k = 0; k < e->ndeps; k++) {
      free(e->dep_names[k]);
      free(e->dep_ranges[k]);
    }
    free(e->dep_names);
    free(e->dep_ranges);
  }
  free(r->items);
  memset(r, 0, sizeof *r);
}

int resolve_run(const char *const *root_names, const char *const *root_ranges,
                int nroots, const ResolveInput *in,
                ResolveResult *out, char *err, size_t errsz) {
  memset(out, 0, sizeof *out);
  if (err && errsz) err[0] = 0;
  RState st;
  memset(&st, 0, sizeof st);
  st.in = in;
  st.fail_depth = 1 << 30;

  for (int i = 0; i < nroots; i++) {
    RNode *n = node_get(&st, root_names[i]);
    node_add_constraint(n, root_ranges[i], "<project>");
  }

  int rc = resolve_node(&st, 0, err, errsz);
  if (rc == RES_OK) {
    const char **path = por_calloc(st.nnodes ? (size_t)st.nnodes : 1,
                                   sizeof(char *));
    for (int i = 0; i < st.nnodes && rc == RES_OK; i++) {
      path[0] = NULL;
      if (cycle_check(&st, st.nodes[i].name, path, 0, err, errsz) != 0)
        rc = RES_ERR;
    }
    free(path);
  }

  if (rc == RES_OK) {
    out->items = por_calloc(st.nnodes ? (size_t)st.nnodes : 1, sizeof(ResolveEntry));
    for (int i = 0; i < st.nnodes; i++) {
      RNode *n = &st.nodes[i];
      if (n->chosen < 0) continue;
      RegVersion *v = &n->vers.items[n->chosen];
      ResolveEntry *e = &out->items[out->n++];
      e->name = por_strdup(n->name);
      e->version = por_strdup(v->version);
      e->sha256 = por_strdup(v->sha256);
      e->artifact = por_strdup(v->artifact_url);
      e->repository = por_strdup(v->repository ? v->repository : "");
      e->ndeps = v->ndeps;
      e->dep_names = por_calloc(v->ndeps ? (size_t)v->ndeps : 1, sizeof(char *));
      e->dep_ranges = por_calloc(v->ndeps ? (size_t)v->ndeps : 1, sizeof(char *));
      for (int k = 0; k < v->ndeps; k++) {
        e->dep_names[k] = por_strdup(v->dep_names[k]);
        e->dep_ranges[k] = por_strdup(v->dep_ranges[k]);
      }
    }
    for (int i = 0; i < out->n; i++)
      for (int k = i + 1; k < out->n; k++)
        if (strcmp(out->items[k].name, out->items[i].name) < 0) {
          ResolveEntry t = out->items[i];
          out->items[i] = out->items[k];
          out->items[k] = t;
        }
  } else {
    resolve_result_free(out);
  }

  for (int i = 0; i < st.nnodes; i++) {
    RNode *n = &st.nodes[i];
    for (int c = 0; c < n->ncons; c++) {
      free(n->cons[c].range);
      free(n->cons[c].by);
    }
    free(n->cons);
    free(n->name);
    if (n->loaded) reg_versions_free(&n->vers);
  }
  free(st.nodes);
  return rc == RES_OK ? 0 : -1;
}
