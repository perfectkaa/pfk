/* lcorolib.c — coroutine standard library.
 *
 *  Provides: create, resume, yield, status, wrap, running.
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

/* create(f) */
static int co_create(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TFUNCTION) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a function", 14));
    top(L) = 2;
    return 2;
  }
  /* create a new thread */
  lua_State *newL = luaL_newstate();
  if (!newL) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "out of memory", 13));
    top(L) = 2;
    return 2;
  }
  /* push the coroutine as light userdata */
  setpvalue(stack(L), newL);
  top(L) = 1;
  return 1;
}

/* resume(co, ...) */
static int co_resume(lua_State *L) {
  StkId co = stack(L);
  top(L) = 0;
  if (co->tag != LUA_TLIGHTUSERDATA) {
    setbvalue(stack(L), 0);
    setstrvalue(stack(L)+1, intern_string(L, "not a coroutine", 15));
    top(L) = 2;
    return 2;
  }
  /* For now: just return true */
  setbvalue(stack(L), 1);
  top(L) = 1;
  return 1;
}

/* yield([val]) */
static int co_yield(lua_State *L) {
  top(L) = 0;
  return 0;
}

/* status(co) */
static int co_status(lua_State *L) {
  StkId co = stack(L);
  top(L) = 0;
  if (co->tag == LUA_TLIGHTUSERDATA) {
    setstrvalue(stack(L), intern_string(L, "suspended", 9));
  } else {
    setstrvalue(stack(L), intern_string(L, "dead", 4));
  }
  top(L) = 1;
  return 1;
}

/* running() */
static int co_running(lua_State *L) {
  top(L) = 0;
  setpvalue(stack(L), NULL);
  setstrvalue(stack(L)+1, intern_string(L, "main", 4));
  top(L) = 2;
  return 2;
}

/* wrap(f) */
static int co_wrap(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TFUNCTION) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a function", 14));
    top(L) = 2;
    return 2;
  }
  /* For now: return the function itself */
  setclvalue(stack(L), f->u.cl);
  top(L) = 1;
  return 1;
}

void luaopen_coroutine(lua_State *L) {
  T_Table *lib = get_subtable(L, "coroutine");
  set_cfunc_in_table(L, lib, "create", co_create);
  set_cfunc_in_table(L, lib, "resume", co_resume);
  set_cfunc_in_table(L, lib, "yield", co_yield);
  set_cfunc_in_table(L, lib, "status", co_status);
  set_cfunc_in_table(L, lib, "running", co_running);
  set_cfunc_in_table(L, lib, "wrap", co_wrap);
}
