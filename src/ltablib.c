/* ltablib.c — table standard library.
 *
 *  Provides: insert, remove, concat, sort, unpack, getn.
 */
#include "lcore.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>

static void set_cfunc_in_table(lua_State *L, T_Table *parent, const char *name, lua_CFunction f) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.f = f;
  cl->u.c.nup = 0;
  cl->u.c.upval = NULL;
  setclvalue(&val, cl);
  table_set(L, parent, &key, &val);
}

static T_Table *get_subtable(lua_State *L, const char *name) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  table_get(L, L->gtable, &key, &val);
  if (val.tag != LUA_TTABLE) {
    T_Table *t = (T_Table *)malloc(sizeof(T_Table));
    memset(t, 0, sizeof(*t));
    t->array = (TValue *)calloc(1, sizeof(TValue));
    setnilvalue(&t->array[0]);
    t->nasize = 0;
    t->hash = (T_Node *)calloc(8, sizeof(T_Node));
    t->nhsize = 8;
    t->metatable = NULL;
    settabvalue(&val, t);
    table_set(L, L->gtable, &key, &val);
    return t;
  }
  return val.u.tab;
}

static void grow_array(T_Table *t, int idx) {
  if (idx <= t->nasize) return;
  int ns = t->nasize ? t->nasize : 1;
  while (ns < idx) ns *= 2;
  TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * ns);
  t->array = na;
  for (int i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
  t->nasize = ns;
}

/* insert(t, [pos,] value) */
/* BUGFIX: insert/remove/concat used t->nasize (array CAPACITY) as the
 * length, and insert(t, v) treated `v` (arg 2) as the position slot's
 * value only when 3 args were given; 2-arg insert read arg 3 = garbage.
 * All length math now uses the border (#t) and goes through
 * table_get/table_set so the array/hash invariants and lock hold. */
static int tlen(lua_State *L, StkId t) { return table_len(L, t); }
static void tget(lua_State *L, T_Table *tb, int i, TValue *out) {
  TValue k; setnvalue(&k, (lua_Number)i); table_get(L, tb, &k, out);
}
static void tset(lua_State *L, T_Table *tb, int i, const TValue *v) {
  TValue k; setnvalue(&k, (lua_Number)i); table_set(L, tb, &k, v);
}
static int t_insert(lua_State *L) {
  int nargs = top(L);
  TValue tv = stack(L)[0];
  TValue a1 = stack(L)[1];
  TValue a2 = stack(L)[2];
  top(L) = 0;
  if (tv.tag != LUA_TTABLE) return 0;
  T_Table *tb = tv.u.tab;
  int n = tlen(L, &tv);
  int p;
  TValue val;
  if (nargs >= 3) {
    p = (a1.tag == LUA_TNUMBER) ? (int)a1.u.n : n + 1;
    if (p < 1) p = 1;
    if (p > n + 1) p = n + 1;
    val = a2;
  } else {
    p = n + 1;
    val = a1;
  }
  (void)grow_array;
  for (int i = n; i >= p; i--) {
    TValue x; tget(L, tb, i, &x); tset(L, tb, i + 1, &x);
  }
  tset(L, tb, p, &val);
  return 0;
}

/* remove(t [, pos]) */
static int t_remove(lua_State *L) {
  int nargs = top(L);
  TValue tv = stack(L)[0];
  TValue pv = stack(L)[1];
  top(L) = 0;
  if (tv.tag != LUA_TTABLE) return 0;
  T_Table *tb = tv.u.tab;
  int n = tlen(L, &tv);
  int p = (nargs >= 2 && pv.tag == LUA_TNUMBER) ? (int)pv.u.n : n;
  if (n == 0 || p < 1 || p > n) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  TValue old; tget(L, tb, p, &old);
  for (int i = p; i < n; i++) {
    TValue x; tget(L, tb, i + 1, &x); tset(L, tb, i, &x);
  }
  TValue nil; setnilvalue(&nil);
  tset(L, tb, n, &nil);
  *stack(L) = old;
  top(L) = 1;
  return 1;
}

/* concat(t [, sep [, i [, j]]]) */
static int t_concat(lua_State *L) {
  StkId t = stack(L);
  StkId sep = stack(L) + 1;
  top(L) = 0;
  if (t->tag != LUA_TTABLE) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  T_Table *tb = t->u.tab;
  const char *seps = (sep->tag == LUA_TSTRING) ? sep->u.s->data : "";
  int seplen = (int)strlen(seps);
  /* BUGFIX: iterate the border (#t), not the array capacity (which
   * appended "nil" entries), and use a 32-byte number buffer: snprintf
   * into tmp[16] truncated 15+ digit numbers and memcpy'd the
   * UNtruncated length (stack over-read). */
  int n = tlen(L, t);
  size_t cap = 64, pos = 0;
  char *buf = (char *)malloc(cap);
  for (int i = 1; i <= n; i++) {
    TValue x; tget(L, tb, i, &x);
    char tmp[40];
    const char *piece; size_t pl;
    if (x.tag == LUA_TSTRING) { piece = x.u.s->data; pl = x.u.s->len; }
    else {
      int w;
      if (x.tag == LUA_TNUMBER) w = snprintf(tmp, sizeof(tmp), "%.14g", x.u.n);
      else if (x.tag == LUA_TBOOLEAN) w = snprintf(tmp, sizeof(tmp), "%s", x.u.b ? "true" : "false");
      else w = snprintf(tmp, sizeof(tmp), "nil");
      if (w < 0) w = 0;
      if (w >= (int)sizeof(tmp)) w = (int)sizeof(tmp) - 1;
      piece = tmp; pl = (size_t)w;
    }
    size_t need = pos + pl + (size_t)seplen + 1;
    if (need > cap) { while (cap < need) cap *= 2; buf = (char *)realloc(buf, cap); }
    if (i > 1) { memcpy(buf + pos, seps, (size_t)seplen); pos += (size_t)seplen; }
    memcpy(buf + pos, piece, pl); pos += pl;
  }
  buf[pos] = 0;
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)pos));
  free(buf);
  return 1;
}

/* sort(t [, comp]) */
static int qsort_cmp(const void *a, const void *b) {
  const TValue *va = (const TValue *)a;
  const TValue *vb = (const TValue *)b;
  if (va->tag == LUA_TNUMBER && vb->tag == LUA_TNUMBER)
    return (va->u.n > vb->u.n) - (va->u.n < vb->u.n);
  if (va->tag == LUA_TSTRING && vb->tag == LUA_TSTRING)
    return strcmp(va->u.s->data, vb->u.s->data);
  return 0;
}

static int t_sort(lua_State *L) {
  StkId t = stack(L);
  top(L) = 0;
  if (t->tag != LUA_TTABLE || t->u.tab->nasize < 2) return 0;
  T_Table *tb = t->u.tab;
  qsort(tb->array, tb->nasize, sizeof(TValue), qsort_cmp);
  return 0;
}

void luaopen_table(lua_State *L) {
  T_Table *lib = get_subtable(L, "table");
  set_cfunc_in_table(L, lib, "insert", t_insert);
  set_cfunc_in_table(L, lib, "remove", t_remove);
  set_cfunc_in_table(L, lib, "concat", t_concat);
  set_cfunc_in_table(L, lib, "sort", t_sort);
}
