#include "vm.h"

/* Mark-and-sweep collector.
 *
 * Roots:
 *   - the operand stack [0, vm->top)
 *   - all module objects (their global tables)
 *   - the pending error value (vm->error_val when vm->has_error)
 *
 * Marking uses an explicit gray stack (iterative DFS): it is cycle-safe
 * and bounded in C-stack depth no matter how deeply nested the object
 * graph is.  Each object records the exact size it was allocated with,
 * so sweeping keeps bytes_alloc accurate and the GC keeps triggering
 * over long-running programs.
 *
 * Invariant for native code: any Value not reachable from those roots must
 * not be live across an allocation (the VM keeps operands on the stack, so
 * this is automatic for bytecode execution).
 */

typedef struct { Obj **v; size_t n, cap; } Gray;

static void gray_push(Gray *g, Obj *o) {
  if (!o || o->marked) return;
  o->marked = 1;
  if (g->n == g->cap) {
    g->cap = g->cap ? g->cap * 2 : 128;
    g->v = por_realloc(g->v, g->cap * sizeof(Obj *));
  }
  g->v[g->n++] = o;
}
static void gray_val(Gray *g, Value v) {
  if (v.tag == VAL_OBJ) gray_push(g, v.o);
}

void gc_mark_obj(VM *vm, Obj *o) {
  (void)vm;
  Gray g = {0};
  gray_push(&g, o);
  while (g.n > 0) {
    Obj *x = g.v[--g.n];
    switch (x->kind) {
      case OBJ_LIST: {
        List *l = (List *)x;
        for (int i = 0; i < l->len; i++) gray_val(&g, l->items[i]);
        break;
      }
      case OBJ_MAP: {
        Map *m = (Map *)x;
        for (int i = 0; i < m->cap; i++)
          if (m->state[i] == 1) {
            gray_val(&g, m->keys[i]);
            gray_val(&g, m->vals[i]);
          }
        break;
      }
      case OBJ_REC: {
        Rec *r = (Rec *)x;
        int nf = vm->im->records[r->rec_idx].nfields;
        for (int i = 0; i < nf; i++) gray_val(&g, r->fields[i]);
        break;
      }
      case OBJ_CLOSURE: {
        Closure *c = (Closure *)x;
        gray_push(&g, (Obj *)c->mod);
        for (int i = 0; i < c->ncells; i++) gray_val(&g, c->cells[i]);
        break;
      }
      case OBJ_CELL:
        gray_val(&g, ((Cell *)x)->v);
        break;
      case OBJ_MODULE: {
        ModuleObj *m = (ModuleObj *)x;
        gray_push(&g, (Obj *)m->name);
        int total = POR_N_PRELUDE + vm->im->modules[m->idx].n_globals;
        for (int i = 0; i < total && i < m->globals_cap; i++)
          gray_val(&g, m->globals[i]);
        break;
      }
      case OBJ_ERROR: {
        ErrObj *e = (ErrObj *)x;
        gray_val(&g, e->message);
        gray_val(&g, e->kind);
        break;
      }
      case OBJ_ITER:
        gray_val(&g, ((Iter *)x)->target);
        break;
      case OBJ_STR: case OBJ_NATIVE:
        break;
    }
  }
  free(g.v);
}

void gc_mark_value(VM *vm, Value v) {
  if (v.tag == VAL_OBJ && v.o) gc_mark_obj(vm, v.o);
}

static void mark_roots(VM *vm) {
  for (int i = 0; i < vm->top; i++) gc_mark_value(vm, vm->stack[i]);
  for (int i = 0; i < vm->n_tmp_roots; i++)
    gc_mark_value(vm, vm->tmp_roots[i]);
  for (int i = 0; i < vm->n_dbg_roots; i++)
    gc_mark_value(vm, vm->dbg_roots[i]);
  for (int i = 0; i < vm->n_mods; i++)
    if (vm->mod_objs[i]) gc_mark_obj(vm, (Obj *)vm->mod_objs[i]);
  if (vm->has_error) gc_mark_value(vm, vm->error_val);
}

void gc_collect(VM *vm) {
  mark_roots(vm);

  Obj **link = &vm->objects;
  Obj *o = vm->objects;
  while (o) {
    if (o->marked) {
      o->marked = 0;
      link = &o->next;
      o = o->next;
    } else {
      Obj *dead = o;
      o = o->next;
      *link = o;
      switch (dead->kind) {
        case OBJ_LIST: free(((List *)dead)->items); break;
        case OBJ_MAP: {
          Map *m = (Map *)dead;
          free(m->keys); free(m->vals); free(m->state);
          break;
        }
        case OBJ_REC: free(((Rec *)dead)->fields); break;
        case OBJ_CLOSURE: free(((Closure *)dead)->cells); break;
        case OBJ_MODULE: free(((ModuleObj *)dead)->globals); break;
        default: break;
      }
      /* exact accounting: subtract what gc_alloc added for this object */
      if (vm->bytes_alloc >= dead->size) vm->bytes_alloc -= dead->size;
      else vm->bytes_alloc = 0;
      free(dead);
    }
  }
  vm->next_gc = vm->bytes_alloc * 2;
  if (vm->next_gc < 1024 * 1024) vm->next_gc = 1024 * 1024;
}
