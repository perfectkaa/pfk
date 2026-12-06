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
static int t_insert(lua_State *L) {
  StkId t = stack(L);
  StkId pos = stack(L) + 1;
  StkId val = stack(L) + 2;
  top(L) = 0;
  if (t->tag != LUA_TTABLE) return 0;
  T_Table *tb = t->u.tab;
  int p;
  if (pos->tag == LUA_TNUMBER) {
    p = (int)pos->u.n;
    if (p < 1) p = 1;
  } else {
    p = tb->nasize + 1;
  }
  grow_array(tb, p + 1);
  /* shift */
  for (int i = tb->nasize; i >= p; i--)
    tb->array[i] = tb->array[i-1];
  tb->array[p-1] = *val;
  return 0;
}

/* remove(t [, pos]) */
static int t_remove(lua_State *L) {
  StkId t = stack(L);
  StkId pos = stack(L) + 1;
  top(L) = 0;
  if (t->tag != LUA_TTABLE) return 0;
  T_Table *tb = t->u.tab;
  int p;
  if (pos->tag == LUA_TNUMBER)
    p = (int)pos->u.n;
  else
    p = tb->nasize;
  if (p < 1 || p > tb->nasize) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  TValue old = tb->array[p-1];
  for (int i = p; i < tb->nasize; i++)
    tb->array[i-1] = tb->array[i];
  setnilvalue(&tb->array[tb->nasize-1]);
  tb->nasize--;
  top(L) = 1;
  *stack(L) = old;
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
  int total = 0;
  for (int i = 0; i < tb->nasize; i++) {
    if (tb->array[i].tag == LUA_TSTRING)
      total += (int)tb->array[i].u.s->len + seplen;
    else
      total += 16 + seplen;
  }
  char *buf = (char *)malloc(total + 1);
  int pos = 0;
  for (int i = 0; i < tb->nasize; i++) {
    if (i > 0) {
      memcpy(buf + pos, seps, seplen);
      pos += seplen;
    }
    if (tb->array[i].tag == LUA_TSTRING) {
      memcpy(buf + pos, tb->array[i].u.s->data, tb->array[i].u.s->len);
      pos += (int)tb->array[i].u.s->len;
    } else {
      char tmp[16];
      int n;
      if (tb->array[i].tag == LUA_TNUMBER)
        n = snprintf(tmp, 16, "%.14g", tb->array[i].u.n);
      else if (tb->array[i].tag == LUA_TBOOLEAN)
        n = snprintf(tmp, 16, "%s", tb->array[i].u.b ? "true" : "false");
      else
        n = snprintf(tmp, 16, "nil");
      memcpy(buf + pos, tmp, n);
      pos += n;
    }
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
