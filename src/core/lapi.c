/* lapi.c — public C API implementation.
 *
 *  Value access, stack management, metatables, coroutines,
 *  arithmetic, references, GC stubs, debugging.
 */
#include "lcore.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---------------- stack management ---------------- */
int lua_gettop(lua_State *L) { return top(L); }

void lua_settop(lua_State *L, int n) {
  if (n >= 0) {
    int cur = top(L);
    while (top(L) < n) {
      /* ensure capacity for slot top()+1 (the one we are about to write). */
      if (top(L) + 1 >= L->thread.stacksize) {
        int oldsz_ = L->thread.stacksize;
        L->thread.stacksize *= 2;
        L->thread.stack = (TValue *)realloc(L->thread.stack,
                                            sizeof(TValue) * L->thread.stacksize);
        if (L->thread.stack)
          for (int i_ = oldsz_; i_ < L->thread.stacksize; i_++)
            setnilvalue(&L->thread.stack[i_]);
      }
      top(L)++;
      setnilvalue(stack(L) + top(L));
    }
    if (cur > n) top(L) = n;
  } else {
    top(L) = top(L) + n + 1;
  }
}

void lua_pop(lua_State *L, int n) {
  top(L) = (top(L) >= n) ? top(L) - n : 0;
}

void lua_pushvalue(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  stack(L)[top(L)] = *p;
}

void lua_pushnil(lua_State *L) {
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setnilvalue(stack(L) + top(L));
}

void lua_pushnumber(lua_State *L, lua_Number n) {
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setnvalue(stack(L) + top(L), n);
}

void lua_pushinteger(lua_State *L, lua_Integer n) {
  lua_pushnumber(L, (lua_Number)n);
}

void lua_pushboolean(lua_State *L, int b) {
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setbvalue(stack(L) + top(L), b);
}

void lua_pushlightuserdata(lua_State *L, void *p) {
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setpvalue(stack(L) + top(L), p);
}

void lua_pushlstring(lua_State *L, const char *s, size_t len) {
  T_String *st = intern_string(L, s, (unsigned int)len);
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setstrvalue(stack(L) + top(L), st);
}

const char *lua_pushstring(lua_State *L, const char *s) {
  if (!s) { lua_pushnil(L); return NULL; }
  T_String *st = intern_string(L, s, (unsigned int)strlen(s));
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setstrvalue(stack(L) + top(L), st);
  return st->data;
}

void lua_pushthread(lua_State *L) {
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  stack(L)[top(L)].tag = LUA_TTHREAD;
  stack(L)[top(L)].u.co = &L->thread;
}

/* ---------------- value accessors ---------------- */
int lua_type(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag;
}

int lua_isnumber(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TNUMBER;
}

int lua_isstring(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TSTRING;
}

int lua_isfunction(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TFUNCTION;
}

int lua_istable(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TTABLE;
}

int lua_islightuserdata(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TLIGHTUSERDATA;
}

int lua_isnil(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TNIL;
}

int lua_isboolean(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TBOOLEAN;
}

int lua_isthread(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->tag == LUA_TTHREAD;
}

int lua_isinteger(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag != LUA_TNUMBER) return 0;
  double d = p->u.n;
  return d == (double)(long long)d;
}

lua_Number lua_tonumber(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag == LUA_TNUMBER) return p->u.n;
  if (p->tag == LUA_TSTRING && p->u.s) {
    char *end;
    double d = strtod(p->u.s->data, &end);
    if (end != p->u.s->data) return d;
  }
  return 0.0;
}

int lua_toboolean(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag == LUA_TBOOLEAN) return p->u.b;
  if (p->tag == LUA_TNIL) return 0;
  return 1;
}

size_t lua_rawlen(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag == LUA_TSTRING) return p->u.s ? p->u.s->len : 0;
  if (p->tag == LUA_TTABLE)  return (size_t)p->u.tab->nasize;
  return 0;
}

void *lua_touserdata(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  return p->u.ptr;
}

/* ---------------- generic get/set ---------------- */
void lua_geti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t || n < 1 || n > t->nasize) return;
  *p = t->array[n - 1];
}

void lua_seti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  top(L)--;
  if (!t || n < 1) return;
  if (n > t->nasize) {
    int ns = t->nasize ? t->nasize : 1;
    while (ns < n) ns *= 2;
    TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * ns);
    t->array = na;
    for (int i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
    t->nasize = ns;
  }
  t->array[n - 1] = *val;
}

void lua_gettable(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId key = stack(L) + top(L);
  top(L)--;
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t) return;
  TValue val;
  table_get(L, t, key, &val);
  *p = val;
}

void lua_settable(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  StkId key = stack(L) + top(L) - 2;
  top(L)--;
  if (!t) return;
  table_set(L, t, key, val);
}

/* ---------------- metatables ---------------- */
int lua_getmetatable(lua_State *L, int objectindex) {
  StkId p = index2adr(L, objectindex);
  T_Table *mt = NULL;
  if (p->tag == LUA_TTABLE) mt = p->u.tab->metatable;
  if (!mt) return 0;
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  settabvalue(stack(L) + top(L), mt);
  return 1;
}

int lua_setmetatable(lua_State *L, int objectindex) {
  StkId p = index2adr(L, objectindex);
  StkId mt = stack(L) + top(L) - 1;
  top(L)--;
  if (p->tag == LUA_TTABLE) p->u.tab->metatable = mt->u.tab;
  return 1;
}

/* ---------------- coroutine API ---------------- */
int lua_resume(lua_State *L, lua_State *from, int narg, int *nret) {
  (void)from;
  L->thread.status = 0;
  if (nret) *nret = narg;
  return 0;
}

int lua_yield(lua_State *L, int nresults) {
  (void)nresults;
  L->thread.status = 1;
  return 0;
}

int lua_closethread(lua_State *L, lua_State *from) {
  (void)from;
  L->thread.status = 3;
  return 0;
}

void lua_resetthread(lua_State *L) {
  L->thread.status = 0;
}

/* ---------------- arithmetic ---------------- */
void lua_arith(lua_State *L, int op) {
  StkId b = stack(L) + top(L) - 2;
  StkId a = stack(L) + top(L) - 1;
  top(L)--;
  double av = (a->tag == LUA_TNUMBER) ? a->u.n :
              (a->tag == LUA_TSTRING ? strtod(a->u.s->data, NULL) : 0.0);
  double bv = (b->tag == LUA_TNUMBER) ? b->u.n :
              (b->tag == LUA_TSTRING ? strtod(b->u.s->data, NULL) : 0.0);
  double r = 0;
  switch (op) {
    case 1: r = av + bv; break;
    case 2: r = av - bv; break;
    case 3: r = av * bv; break;
    case 4: r = av / bv; break;
    case 5: {
      r = fmod(av, bv);
      if (r != 0 && ((r < 0) != (bv < 0))) r += bv;
      break;
    }
    case 6: r = pow(av, bv); break;
    default: r = -av; break;
  }
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setnvalue(stack(L) + top(L), r);
}

int lua_compare(lua_State *L, int i1, int i2, int op) {
  StkId a = index2adr(L, i1);
  StkId b = index2adr(L, i2);
  double av = (a->tag == LUA_TNUMBER) ? a->u.n : 0.0;
  double bv = (b->tag == LUA_TNUMBER) ? b->u.n : 0.0;
  switch (op) {
    case 1: return av <  bv;
    case 2: return av <= bv;
    case 3: return av == bv;
    case 4: return av != bv;
    case 5: return av >  bv;
    case 6: return av >= bv;
  }
  return 0;
}

void lua_concat(lua_State *L, int n) {
  size_t total = 0;
  for (int i = 0; i < n; i++) {
    StkId p = stack(L) + top(L) - n + i;
    total += (p->tag == LUA_TSTRING) ? p->u.s->len : 16;
  }
  char *buf = (char *)malloc(total + 1);
  int pos = 0;
  for (int i = 0; i < n; i++) {
    StkId p = stack(L) + top(L) - n + i;
    if (p->tag == LUA_TSTRING) {
      memcpy(buf + pos, p->u.s->data, p->u.s->len);
      pos += (int)p->u.s->len;
    } else {
      char tmp[16];
      int l = snprintf(tmp, 16, "%.14g",
                       p->tag == LUA_TNUMBER ? p->u.n : 0);
      memcpy(buf + pos, tmp, l);
      pos += l;
    }
  }
  buf[pos] = 0;
  for (int i = 0; i < n; i++) top(L)--;
  T_String *st = intern_string(L, buf, (unsigned int)pos);
  free(buf);
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setstrvalue(stack(L) + top(L), st);
}

/* ---------------- references ---------------- */
int lua_ref(lua_State *L, int t) {
  (void)t;
  int n = (L->registry->array[1].tag == LUA_TNIL) ? 0 :
          (int)L->registry->array[1].u.n;
  n++;
  setnvalue(&L->registry->array[1], n);
  return n;
}

void lua_unref(lua_State *L, int t, int ref) {
  (void)t; (void)ref;
}

/* ---------------- debugging ---------------- */
int lua_getstack(lua_State *L, int level, lua_Debug *ar) {
  (void)L; (void)level;
  ar->event = 0;
  ar->name = NULL;
  ar->currentline = 0;
  ar->linedefined = 0;
  return 0;
}

const char *lua_getinfo(lua_State *L, const char *what, lua_Debug *ar) {
  (void)L; (void)what;
  ar->what = "";
  return ar->what;
}

int lua_sethook(lua_State *L, void (*func)(lua_State *L), int mask, int count) {
  L->hookfunc = func;
  L->hookmask = mask;
  L->hookcount = count;
  return 0;
}

/* ---------------- error / pcall ---------------- */
void lua_error(lua_State *L) {
  L->errbuf[0] = 0;
}

/* Note: lua_pcall and lua_call are defined in lvm.c */

/* ---------------- PFK simplified helpers ----------------
 *  Thin wrappers so embedders can do the common patterns in one
 *  call.  These are the "simplified syntax" of the C API.
 */
#include <stdio.h>

int pfk_dofile(lua_State *L, const char *filename) {
  FILE *f = fopen(filename, "rb");
  if (!f) return 1;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *src = (char*)malloc((size_t)sz + 1);
  if (!src) { fclose(f); return 1; }
  size_t got = fread(src, 1, (size_t)sz, f);
  src[got] = 0;
  fclose(f);
  /* Use the internal compiler directly: signature is
   * compile_push(L, src, len, name).  This avoids the public
   * lua_load reader-based API which is a stub in this build. */
  extern int compile_push(lua_State *L, const char *src, size_t len, const char *name);
  int r = compile_push(L, src, got, filename);
  free(src);
  if (r == 0) r = lua_pcall(L, 0, LUA_MULTRET, 0);
  return r;
}

int pfk_call_string(lua_State *L, const char *code, int nresults) {
  extern int compile_push(lua_State *L, const char *src, size_t len, const char *name);
  int r = compile_push(L, code, strlen(code), "=pfk");
  if (r != 0) return r;
  return lua_pcall(L, 0, nresults, 0);
}

int pfk_register_cfunction(lua_State *L, const char *name, lua_CFunction fn) {
  (void)name;
  lua_pushcfunction_stub(L, fn);
  return 0;
}

/* lua_pushcfunction_stub is implemented in lbaselib.c, which owns
 *  the global-table registration.  Declared here for the link. */

/* PFK-named wrappers over lua_ state functions */
pfk_State *pfk_newstate(lua_Alloc f, void *ud) { return lua_newstate(f, ud); }
pfk_State *pfkL_newstate(void)                  { return luaL_newstate(); }
void       pfk_close(pfk_State *L)              { lua_close(L); }

/* ---------------- GC / status ---------------- */
void lua_gc(lua_State *L, int what, int data) {
  (void)L; (void)what; (void)data;
}

int lua_status(lua_State *L) {
  return L->thread.status;
}

int lua_getmetafield(lua_State *L, int objectindex, const char *e) {
  (void)L; (void)objectindex; (void)e;
  return 0;
}

void lua_setupvalue(lua_State *L, int idx) {
  (void)L; (void)idx;
}

const char *lua_tostring(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag == LUA_TSTRING) return p->u.s->data;
  return NULL;
}

int lua_tocfunction(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (p->tag == LUA_TFUNCTION && p->u.cl->isC) return 1;
  return 0;
}

void lua_len(lua_State *L, int index) {
  StkId p = index2adr(L, index);
  if (top(L) + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  if (p->tag == LUA_TSTRING)
    setnvalue(stack(L) + top(L), (lua_Number)p->u.s->len);
  else if (p->tag == LUA_TTABLE)
    setnvalue(stack(L) + top(L), (lua_Number)p->u.tab->nasize);
  else
    setnilvalue(stack(L) + top(L));
}

void lua_setcfunction(lua_State *L, lua_CFunction f) {
  (void)L; (void)f;
}

/* ---------------- state manipulation ---------------- */
lua_Alloc lua_getallocf(lua_State *L, void **ud) {
  if (ud) *ud = L->ud;
  return L->allocf;
}

void lua_setallocf(lua_State *L, lua_Alloc f, void *ud) {
  L->allocf = f;
  L->ud = ud;
}

lua_State *lua_newthread(lua_State *L) {
  lua_State *newL = lua_newstate(L->allocf, L->ud);
  if (!newL) return NULL;
  newL->thread.parent = &L->thread;
  return newL;
}

const char *lua_typename(lua_State *L, int t) {
  (void)L;
  switch (t) {
    case LUA_TNIL:            return "nil";
    case LUA_TBOOLEAN:        return "boolean";
    case LUA_TLIGHTUSERDATA:  return "light C object";
    case LUA_TNUMBER:         return "number";
    case LUA_TSTRING:         return "string";
    case LUA_TTABLE:          return "table";
    case LUA_TFUNCTION:       return "function";
    case LUA_TUSERDATA:       return "userdata";
    case LUA_TTHREAD:         return "thread";
    default:                  return "?";
  }
}
