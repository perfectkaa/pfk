/* ldebuglib.c — debug standard library.
 *
 *  Provides: tracebacks, gethook, sethook, getinfo, getlocal,
 *            setlocal, getupvalue, setupvalue.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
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

/* traceback([message [, level]]) */
static int d_traceback(lua_State *L) {
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, "stack traceback:", 18));
  top(L) = 1;
  return 1;
}

/* gethook() */
static int d_gethook(lua_State *L) {
  top(L) = 0;
  setnilvalue(stack(L));
  setnvalue(stack(L)+1, 0);
  top(L) = 2;
  return 2;
}

/* sethook(func, mask, count) */
static int d_sethook(lua_State *L) {
  top(L) = 0;
  return 0;
}

/* getinfo(what, func) */
static int d_getinfo(lua_State *L) {
  top(L) = 0;
  T_Table *t = (T_Table *)malloc(sizeof(T_Table));
  memset(t, 0, sizeof(*t));
  t->array = (TValue *)malloc(sizeof(TValue));
  setnilvalue(&t->array[0]);
  t->nasize = 0;
  t->hash = (T_Node *)malloc(sizeof(T_Node) * 4);
  for (int i = 0; i < 4; i++) {
    setnilvalue(&t->hash[i].key);
    setnilvalue(&t->hash[i].val);
  }
  t->nhsize = 4;
  t->metatable = NULL;
  settabvalue(stack(L), t);
  top(L) = 1;
  return 1;
}

/* getlocal(thread, level, index) */
static int d_getlocal(lua_State *L) {
  top(L) = 0;
  setnilvalue(stack(L));
  setnilvalue(stack(L)+1);
  top(L) = 2;
  return 2;
}

/* setlocal(thread, level, index, value) */
static int d_setlocal(lua_State *L) {
  top(L) = 0;
  setnilvalue(stack(L));
  top(L) = 1;
  return 1;
}

/* getupvalue(f, index) */
static int d_getupvalue(lua_State *L) {
  top(L) = 0;
  setnilvalue(stack(L));
  setnilvalue(stack(L)+1);
  top(L) = 2;
  return 2;
}

/* setupvalue(f, index, value) */
static int d_setupvalue(lua_State *L) {
  top(L) = 0;
  setnilvalue(stack(L));
  top(L) = 1;
  return 1;
}

void luaopen_debug(lua_State *L) {
  T_Table *lib = get_subtable(L, "debug");
  set_cfunc_in_table(L, lib, "traceback", d_traceback);
  set_cfunc_in_table(L, lib, "gethook", d_gethook);
  set_cfunc_in_table(L, lib, "sethook", d_sethook);
  set_cfunc_in_table(L, lib, "getinfo", d_getinfo);
  set_cfunc_in_table(L, lib, "getlocal", d_getlocal);
  set_cfunc_in_table(L, lib, "setlocal", d_setlocal);
  set_cfunc_in_table(L, lib, "getupvalue", d_getupvalue);
  set_cfunc_in_table(L, lib, "setupvalue", d_setupvalue);
}
