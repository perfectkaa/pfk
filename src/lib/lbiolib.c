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
  int narg_open = top(L);
  top(L) = 0;
  if (f->tag != LUA_TSTRING) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  /* BUGFIX: mode argument was ignored (always "r"); validate it. */
  const char *mode = "r";
  if (narg_open >= 2 && (f+1)->tag == LUA_TSTRING) mode = (f+1)->u.s->data;
  {
    const char *m = mode;
    int okm = (*m == 'r' || *m == 'w' || *m == 'a');
    if (okm) { m++; if (*m == '+') m++; if (*m == 'b') m++; okm = (*m == 0); }
    if (!okm) {
      setnilvalue(stack(L));
      setstrvalue(stack(L)+1, intern_string(L, "invalid mode", 12));
      top(L) = 2;
      return 2;
    }
  }
  FILE *fp = fopen(f->u.s->data, mode);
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

/* read(f [, fmt]):  fmt = "l" (default, line w/o newline), "L" (keep
 * newline), "a" (whole rest of file, binary-safe), or a byte count n.
 * BUGFIX: was line-only with a 4 KiB truncation and no "a"/count. */
static int i_read(lua_State *L) {
  StkId f = stack(L);
  int nargs = top(L);
  top(L) = 0;
  if (nargs < 1 || f->tag != LUA_TLIGHTUSERDATA || !f->u.ptr) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  FILE *fp = (FILE*)f->u.ptr;
  char fmt = 'l';
  long count = -1;
  if (nargs >= 2) {
    StkId a = f + 1;
    if (a->tag == LUA_TNUMBER) { count = (long)a->u.n; if (count < 0) count = 0; fmt = 'n'; }
    else if (a->tag == LUA_TSTRING) {
      const char *s = a->u.s->data;
      if (*s == '*') s++;
      if (*s == 'a' || *s == 'l' || *s == 'L') fmt = *s;
    }
  }
  size_t cap = 256, len = 0;
  char *buf = (char*)malloc(cap);
  if (!buf) { setnilvalue(stack(L)); top(L) = 1; return 1; }
  int c = 0, got_any = 0;
  for (;;) {
    if (fmt == 'n' && (long)len >= count) break;
    c = fgetc(fp);
    if (c == EOF) break;
    got_any = 1;
    if ((fmt == 'l') && c == '\n') break;
    if (len + 1 >= cap) {
      char *nb = (char*)realloc(buf, cap * 2);
      if (!nb) break;
      buf = nb; cap *= 2;
    }
    buf[len++] = (char)c;
    if (fmt == 'L' && c == '\n') break;
  }
  if (fmt == 'l') while (len > 0 && buf[len-1] == '\r') len--;
  if (!got_any && fmt != 'a' && !(fmt == 'n' && count == 0)) {
    free(buf);
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  T_String *s = intern_string(L, buf, (unsigned int)len);
  free(buf);
  setstrvalue(stack(L), s);
  top(L) = 1;
  return 1;
}

/* write(f, ...).  BUGFIX: top was zeroed before the loop, so nothing
 * was ever written; strings are now written binary-safe by length. */
static int i_write(lua_State *L) {
  StkId f = stack(L);
  int nargs = top(L);
  top(L) = 0;
  if (nargs < 1 || f->tag != LUA_TLIGHTUSERDATA || !f->u.ptr) {
    setbvalue(stack(L), 0);
    top(L) = 1;
    return 1;
  }
  FILE *fp = (FILE*)f->u.ptr;
  for (int i = 1; i < nargs; i++) {
    StkId p = stack(L) + i;
    if (p->tag == LUA_TSTRING)
      fwrite(p->u.s->data, 1, p->u.s->len, fp);
    else if (p->tag == LUA_TNUMBER) {
      double d = p->u.n;
      if (d == (double)(long long)d && d > -1e15 && d < 1e15) fprintf(fp, "%lld", (long long)d);
      else fprintf(fp, "%.14g", d);
    }
  }
  fflush(fp);
  setbvalue(stack(L), 1);
  top(L) = 1;
  return 1;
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
