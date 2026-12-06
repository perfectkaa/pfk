/* lbiolib.c — io standard library.
 *
 *  Provides: open, close, read, write, lines, input, output.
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

/* open(filename [, mode]) */
static int i_open(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TSTRING) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  FILE *fp = fopen(f->u.s->data, "r");
  if (!fp) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "cannot open file", 16));
    top(L) = 2;
    return 2;
  }
  /* push FILE* as light userdata */
  top(L) = 1;
  setpvalue(stack(L), fp);
  return 1;
}

/* read([n]) */
static int i_read(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TLIGHTUSERDATA) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  FILE *fp = (FILE*)f->u.ptr;
  char line[4096];
  if (fgets(line, sizeof(line), fp)) {
    /* strip newline */
    int len = (int)strlen(line);
    while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = 0;
    top(L) = 1;
    setstrvalue(stack(L), intern_string(L, line, (unsigned int)len));
    return 1;
  }
  setnilvalue(stack(L));
  top(L) = 1;
  return 1;
}

/* write(...) */
static int i_write(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TLIGHTUSERDATA) return 0;
  FILE *fp = (FILE*)f->u.ptr;
  for (int i = 1; i <= top(L); i++) {
    StkId p = stack(L) + i - 1;
    if (p->tag == LUA_TSTRING)
      fputs(p->u.s->data, fp);
    else if (p->tag == LUA_TNUMBER)
      fprintf(fp, "%.14g", p->u.n);
  }
  fflush(fp);
  top(L) = 0;
  return 0;
}

/* close() */
static int i_close(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag == LUA_TLIGHTUSERDATA) {
    FILE *fp = (FILE*)f->u.ptr;
    if (fp) fclose(fp);
    setbvalue(stack(L), 1);
  } else {
    setbvalue(stack(L), 0);
  }
  top(L) = 1;
  return 1;
}

/* lines(filename) */
static int i_lines(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag != LUA_TSTRING) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  FILE *fp = fopen(f->u.s->data, "r");
  if (!fp) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "cannot open file", 16));
    top(L) = 2;
    return 2;
  }
  top(L) = 1;
  setpvalue(stack(L), fp);
  return 1;
}

/* input([name]) */
static int i_input(lua_State *L) {
  top(L) = 0;
  setpvalue(stack(L), stdin);
  top(L) = 1;
  return 1;
}

/* output([name]) */
static int i_output(lua_State *L) {
  top(L) = 0;
  setpvalue(stack(L), stdout);
  top(L) = 1;
  return 1;
}

void luaopen_io(lua_State *L) {
  T_Table *lib = get_subtable(L, "io");
  set_cfunc_in_table(L, lib, "open", i_open);
  set_cfunc_in_table(L, lib, "read", i_read);
  set_cfunc_in_table(L, lib, "write", i_write);
  set_cfunc_in_table(L, lib, "close", i_close);
  set_cfunc_in_table(L, lib, "lines", i_lines);
  set_cfunc_in_table(L, lib, "input", i_input);
  set_cfunc_in_table(L, lib, "output", i_output);
}
