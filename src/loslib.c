/* loslib.c — os standard library.
 *
 *  Provides: time, date, clock, difftime, tmpname, remove,
 *            rename, execute, getenv, setlocale, execute.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

static void set_num_in_table(lua_State *L, T_Table *parent, const char *name, double v) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  setnvalue(&val, v);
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

/* time([table]) */
static int o_time(lua_State *L) {
  top(L) = 0;
  setnvalue(stack(L), (lua_Number)time(NULL));
  return 1;
}

/* date(format, [t]) */
static int o_date(lua_State *L) {
  StkId fmt = stack(L);
  top(L) = 0;
  if (fmt->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  char buf[256];
  strftime(buf, sizeof(buf), fmt->u.s->data, &tm);
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)strlen(buf)));
  return 1;
}

/* clock() */
static int o_clock(lua_State *L) {
  top(L) = 0;
  setnvalue(stack(L), (lua_Number)clock() / CLOCKS_PER_SEC);
  return 1;
}

/* difftime(t1, t2) */
static int o_difftime(lua_State *L) {
  double t1 = stack(L)->u.n;
  double t2 = (stack(L)+1)->u.n;
  top(L) = 0;
  setnvalue(stack(L), t1 - t2);
  return 1;
}

/* tmpname() */
static int o_tmpname(lua_State *L) {
  char buf[256];
  snprintf(buf, sizeof(buf), "/tmp/lua_%d", (int)getpid());
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)strlen(buf)));
  return 1;
}

/* remove(filename [, options]) */
static int o_remove(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag == LUA_TSTRING) {
    int r = remove(f->u.s->data);
    setbvalue(stack(L), r == 0);
    setstrvalue(stack(L)+1, intern_string(L, r == 0 ? "" : "error", 5));
    top(L) = 2;
    return 2;
  }
  setbvalue(stack(L), 0);
  setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
  top(L) = 2;
  return 2;
}

/* rename(old, new) */
static int o_rename(lua_State *L) {
  StkId oldp = stack(L);
  StkId newp = stack(L)+1;
  top(L) = 0;
  if (oldp->tag == LUA_TSTRING && newp->tag == LUA_TSTRING) {
    int r = rename(oldp->u.s->data, newp->u.s->data);
    setbvalue(stack(L), r == 0);
    if (r != 0) {
      setstrvalue(stack(L)+1, intern_string(L, "error", 5));
      top(L) = 2;
      return 2;
    }
  }
  return 1;
}

/* execute(cmd) */
static int o_execute(lua_State *L) {
  StkId c = stack(L);
  top(L) = 0;
  if (c->tag == LUA_TSTRING) {
    int r = system(c->u.s->data);
    setnvalue(stack(L), r);
    return 1;
  }
  setnvalue(stack(L), -1);
  return 1;
}

/* getenv(var) */
static int o_getenv(lua_State *L) {
  StkId v = stack(L);
  top(L) = 0;
  if (v->tag == LUA_TSTRING) {
    const char *env = getenv(v->u.s->data);
    if (env)
      setstrvalue(stack(L), intern_string(L, env, (unsigned int)strlen(env)));
    else
      setnilvalue(stack(L));
  } else {
    setnilvalue(stack(L));
  }
  top(L) = 1;
  return 1;
}

/* setlocale(category [, loc]) */
static int o_setlocale(lua_State *L) {
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, "C", 1));
  return 1;
}

/* exit([code]) */
static int o_exit(lua_State *L) {
  StkId c = stack(L);
  int code = (c->tag == LUA_TNUMBER) ? (int)c->u.n : 0;
  exit(code);
}

void luaopen_os(lua_State *L) {
  T_Table *lib = get_subtable(L, "os");
  set_cfunc_in_table(L, lib, "time", o_time);
  set_cfunc_in_table(L, lib, "date", o_date);
  set_cfunc_in_table(L, lib, "clock", o_clock);
  set_cfunc_in_table(L, lib, "difftime", o_difftime);
  set_cfunc_in_table(L, lib, "tmpname", o_tmpname);
  set_cfunc_in_table(L, lib, "remove", o_remove);
  set_cfunc_in_table(L, lib, "rename", o_rename);
  set_cfunc_in_table(L, lib, "execute", o_execute);
  set_cfunc_in_table(L, lib, "getenv", o_getenv);
  set_cfunc_in_table(L, lib, "setlocale", o_setlocale);
  set_cfunc_in_table(L, lib, "exit", o_exit);
}
