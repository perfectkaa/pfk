/* lbaselib.c — base standard library.
 *
 *  Provides: print, type, tostring, tonumber, pairs, ipairs,
 *            pcall, xpcall, error, assert, select, unpack,
 *            setmetatable, getmetatable, collectgarbage,
 *            rawget, rawset, rawequal, loadstring, load,
 *            PFK sugar helpers (:=, fn), plus _VERSION and
 *            _G registration.
 *
 *  NOTE: C functions in PFK read their arguments from the
 *  stack's ABSOLUTE indices [0 .. top(L)-1] and write results
 *  starting at [0], then set top(L) to the result count.
 *  The VM (lvm.c) copies args in before the call and copies
 *  results back after.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---------- helpers ---------- */

/* push a C function into the global table under a name */
static void set_cfunc_global(lua_State *L, const char *name, lua_CFunction f) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.f = f;
  cl->u.c.nup = 0;
  cl->u.c.upval = NULL;
  setclvalue(&val, cl);
  table_set(L, L->gtable, &key, &val);
}

static void set_num_global(lua_State *L, const char *name, double v) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  setnvalue(&val, v);
  table_set(L, L->gtable, &key, &val);
}

static void set_str_global(lua_State *L, const char *name, const char *val) {
  TValue key, v;
  T_String *ks = intern_string(L, name, (unsigned int)strlen(name));
  T_String *vs = intern_string(L, val, (unsigned int)strlen(val));
  setstrvalue(&key, ks);
  setstrvalue(&v, vs);
  table_set(L, L->gtable, &key, &v);
}

/* get a global by name into val (may be nil) */
static void get_global_val(lua_State *L, const char *name, TValue *out) {
  TValue key;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  table_get(L, L->gtable, &key, out);
}

/* set a global by name */
static void set_global_val(lua_State *L, const char *name, TValue *val) {
  TValue key;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  table_set(L, L->gtable, &key, val);
}

/* read arg i (0-based, absolute) — returns a pointer or NULL */
static TValue *arg(lua_State *L, int i) {
  if (i < 0 || i >= top(L)) return NULL;
  return stack(L) + i;
}

/* read arg i as number (0 if missing/non-number) */
static __attribute__((unused)) double arg_num(lua_State *L, int i) {
  TValue *p = arg(L, i);
  if (!p || p->tag != LUA_TNUMBER) return 0;
  return p->u.n;
}

/* write result i (0-based) — returns a pointer to the result slot */
static TValue *res(lua_State *L, int i) {
  if (i >= L->thread.stacksize) {
    int ns = L->thread.stacksize * 2;
    if (ns < i + 1) ns = i + 1;
    L->thread.stack = (TValue *)realloc(L->thread.stack, sizeof(TValue) * ns);
    L->thread.stacksize = ns;
  }
  return stack(L) + i;
}

/* ---------- built-in C functions ---------- */

/* print(...) — reads ONLY up to top(L) args.  The caller (do_call in
 * lvm.c) sets top(L) = narg before dispatching, so any garbage beyond
 * that point is ignored.  This is critical: the C staging area [0..narg)
 * is the *only* region the C fn may read. */
static int l_print(lua_State *L) {
  int n = top(L);
  for (int i = 0; i < n; i++) {
    TValue *p = stack(L) + i;
    if (i > 0) fputc('\t', stdout);
    if (p->tag == LUA_TSTRING)
      fputs(p->u.s->data, stdout);
    else if (p->tag == LUA_TNUMBER)
      printf("%.14g", p->u.n);
    else if (p->tag == LUA_TBOOLEAN)
      fputs(p->u.b ? "true" : "false", stdout);
    else if (p->tag == LUA_TNIL)
      fputs("nil", stdout);
    else
      printf("<%s>", lua_typename(L, p->tag));
  }
  fputc('\n', stdout);
  top(L) = 0;
  return 0;
}

/* type(v) */
static int l_type(lua_State *L) {
  TValue *p = arg(L, 0);
  const char *names[] = {
    "nil","boolean","light C object","number","string",
    "table","function","userdata","thread"
  };
  const char *nm = (p && p->tag <= LUA_TTHREAD) ? names[p->tag] : "?";
  top(L) = 0;
  setstrvalue(res(L, 0), intern_string(L, nm, (unsigned int)strlen(nm)));
  top(L) = 1;
  return 1;
}

/* tostring(v) */
static int l_tostring(lua_State *L) {
  TValue *p = arg(L, 0);
  char buf[64];
  int len;
  if (p && p->tag == LUA_TSTRING) {
    len = (int)p->u.s->len;
    memcpy(buf, p->u.s->data, len);
    buf[len] = 0;
  } else if (p && p->tag == LUA_TNUMBER) {
    len = snprintf(buf, sizeof(buf), "%.14g", p->u.n);
  } else if (p && p->tag == LUA_TBOOLEAN) {
    len = snprintf(buf, sizeof(buf), "%s", p->u.b ? "true" : "false");
  } else if (!p || p->tag == LUA_TNIL) {
    len = snprintf(buf, sizeof(buf), "nil");
  } else {
    len = snprintf(buf, sizeof(buf), "<%s>", lua_typename(L, p->tag));
  }
  top(L) = 0;
  setstrvalue(res(L, 0), intern_string(L, buf, (unsigned int)len));
  top(L) = 1;
  return 1;
}

/* tonumber(v [, base]) */
static int l_tonumber(lua_State *L) {
  TValue *p = arg(L, 0);
  double v;
  if (p && p->tag == LUA_TNUMBER)
    v = p->u.n;
  else if (p && p->tag == LUA_TSTRING) {
    /* BUGFIX: non-numeric strings returned 0; Lua returns nil.
     * Accept surrounding whitespace only. */
    const char *s = p->u.s->data;
    char *end = NULL;
    v = strtod(s, &end);
    while (end && (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')) end++;
    if (end == s || !end || *end != 0) {
      top(L) = 0;
      setnilvalue(res(L, 0));
      top(L) = 1;
      return 1;
    }
  } else {
    top(L) = 0;
    return 0;
  }
  top(L) = 0;
  setnvalue(res(L, 0), v);
  top(L) = 1;
  return 1;
}

/* BUGFIX: pairs/ipairs returned the TABLE itself as the iterator, so
 * `for k,v in pairs(t)` could never iterate.  They now return real C
 * iterator functions (next / ipairs_aux) like Lua. */
static int key_eq(const TValue *a, const TValue *b) {
  if (a->tag != b->tag) return 0;
  switch (a->tag) {
    case LUA_TNIL: return 1;
    case LUA_TNUMBER: return a->u.n == b->u.n;
    case LUA_TBOOLEAN: return a->u.b == b->u.b;
    case LUA_TSTRING:
      return a->u.s == b->u.s ||
             (a->u.s->len == b->u.s->len &&
              memcmp(a->u.s->data, b->u.s->data, a->u.s->len) == 0);
    default: return a->u.tab == b->u.tab; /* pointer identity */
  }
}

/* next(t [, k]) → k2, v2  |  nil */
static int l_next(lua_State *L) {
  int nargs = top(L);
  TValue tv = stack(L)[0];
  TValue key; setnilvalue(&key);
  if (nargs >= 2) key = stack(L)[1];
  top(L) = 0;
  if (tv.tag != LUA_TTABLE || !tv.u.tab) {
    setnilvalue(res(L, 0)); top(L) = 1; return 1;
  }
  T_Table *t = tv.u.tab;
  TValue rk, rv;
  int ok = 0;
  pthread_mutex_lock(&pfk_shared_state_lock);
  int pos = 0;            /* linear position: [0,nasize) array, then hash */
  if (key.tag != LUA_TNIL) {
    pos = -1;
    if (key.tag == LUA_TNUMBER) {
      double d = key.u.n;
      if (d >= 1 && d <= t->nasize && d == (double)(int)d &&
          t->array[(int)d - 1].tag != LUA_TNIL)
        pos = (int)d;
    }
    if (pos < 0) {
      for (int j = 0; j < t->nhsize; j++)
        if (t->hash[j].key.tag != LUA_TNIL && key_eq(&t->hash[j].key, &key)) {
          pos = t->nasize + j + 1; break;
        }
    }
    if (pos < 0) pos = t->nasize + t->nhsize; /* unknown key: end */
  }
  for (; pos < t->nasize; pos++)
    if (t->array[pos].tag != LUA_TNIL) {
      setnvalue(&rk, (lua_Number)(pos + 1)); rv = t->array[pos]; ok = 1; break;
    }
  if (!ok)
    for (int j = pos - t->nasize; j >= 0 && j < t->nhsize; j++) {
      T_Node *n = &t->hash[j];
      if (n->key.tag != LUA_TNIL && n->val.tag != LUA_TNIL) {
        rk = n->key; rv = n->val; ok = 1; break;
      }
    }
  pthread_mutex_unlock(&pfk_shared_state_lock);
  if (!ok) { setnilvalue(res(L, 0)); top(L) = 1; return 1; }
  *res(L, 0) = rk;
  *res(L, 1) = rv;
  top(L) = 2;
  return 2;
}

/* ipairs iterator: (t, i) → i+1, t[i+1]  |  nil when t[i+1] is nil */
static int l_ipairs_aux(lua_State *L) {
  TValue tv = stack(L)[0];
  TValue iv = stack(L)[1];
  int nargs = top(L);
  top(L) = 0;
  if (tv.tag != LUA_TTABLE || nargs < 2 || iv.tag != LUA_TNUMBER) {
    setnilvalue(res(L, 0)); top(L) = 1; return 1;
  }
  double i = iv.u.n + 1;
  TValue k, v; setnvalue(&k, i);
  table_get(L, tv.u.tab, &k, &v);
  if (v.tag == LUA_TNIL) { setnilvalue(res(L, 0)); top(L) = 1; return 1; }
  setnvalue(res(L, 0), i);
  *res(L, 1) = v;
  top(L) = 2;
  return 2;
}

static void set_cfunc_val(TValue *v, lua_CFunction f) {
  static T_Closure *cache[2];
  static lua_CFunction fns[2];
  int slot = (f == l_next) ? 0 : 1;
  if (!cache[slot] || fns[slot] != f) {
    T_Closure *cl = (T_Closure *)calloc(1, sizeof(T_Closure));
    cl->isC = 1; cl->u.c.f = f; cl->u.c.nup = 0; cl->u.c.upval = NULL;
    cache[slot] = cl; fns[slot] = f;
  }
  setclvalue(v, cache[slot]);
}

/* pairs(t) → next, t, nil */
static int l_pairs(lua_State *L) {
  TValue t = stack(L)[0];
  int nargs = top(L);
  top(L) = 0;
  set_cfunc_val(res(L, 0), l_next);
  if (nargs >= 1 && t.tag == LUA_TTABLE) *res(L, 1) = t;
  else setnilvalue(res(L, 1));
  setnilvalue(res(L, 2));
  top(L) = 3;
  return 3;
}

/* ipairs(t) → ipairs_aux, t, 0 */
static int l_ipairs(lua_State *L) {
  TValue t = stack(L)[0];
  int nargs = top(L);
  top(L) = 0;
  set_cfunc_val(res(L, 0), l_ipairs_aux);
  if (nargs >= 1 && t.tag == LUA_TTABLE) *res(L, 1) = t;
  else setnilvalue(res(L, 1));
  setnvalue(res(L, 2), 0.0);
  top(L) = 3;
  return 3;
}

/* pcall(f, ...) → ok [, result|error]
 * KNOWN LIMITATION: still a stub (does not call f).  A real pcall needs
 * setjmp-based error unwinding and a call base above the caller's live
 * frame (lua_pcall always runs at PFK_CSTAGE and would clobber the
 * running chunk's registers).  Tracked in docs/USAGE.md. */
/* FEATURE: real pcall — the stub above is replaced.  Runs f above all
 * live frames under a setjmp handler (pfk_pcall_staged in lvm.c). */
static int l_pcall(lua_State *L) {
  int n = top(L);
  if (n < 1) {
    top(L) = 0;
    setbvalue(res(L, 0), 0);
    setstrvalue(res(L, 1), intern_string(L, "bad argument #1 to 'pcall' (value expected)", 43));
    top(L) = 2;
    return 2;
  }
  return pfk_pcall_staged(L, n - 1);
}

/* xpcall(f, handler, ...) → true, ... | false, handler(err) */
static int l_xpcall(lua_State *L) {
  int n = top(L);
  if (n < 2) return l_pcall(L);
  TValue handler = stack(L)[1];
  /* remove handler from the staged args: f, a1, a2 ... */
  for (int i = 1; i < n - 1; i++) stack(L)[i] = stack(L)[i + 1];
  top(L) = n - 1;
  int r = pfk_pcall_staged(L, n - 2);
  if (r == 2 && stack(L)[0].tag == LUA_TBOOLEAN && !stack(L)[0].u.b &&
      handler.tag == LUA_TFUNCTION) {
    TValue err = stack(L)[1];
    stack(L)[0] = handler;
    stack(L)[1] = err;
    top(L) = 2;
    int r2 = pfk_pcall_staged(L, 1);
    TValue hv = (r2 >= 2) ? stack(L)[1] : (TValue){ .tag = LUA_TNIL };
    top(L) = 0;
    setbvalue(res(L, 0), 0);
    *res(L, 1) = hv;
    top(L) = 2;
    return 2;
  }
  return r;
}

/* error(msg [, level]) */
/* BUGFIX: error() just returned its message (execution continued).
 * It now raises: the value propagates to the nearest pcall, or aborts
 * the script with "pfk: <msg>" and exit status 1. */
static int l_error(lua_State *L) {
  TValue e;
  if (top(L) >= 1) e = stack(L)[0];
  else setnilvalue(&e);
  top(L) = 0;
  pfk_throw(L, &e);
}

/* BUGFIX: assert(false, msg) returned (nil, msg) and kept going.
 * Lua semantics: return all args on success, raise msg on failure. */
static int l_assert(lua_State *L) {
  int n = top(L);
  TValue *p = arg(L, 0);
  if (p && !isfalse(p))
    return n;                 /* args already in [0..n) */
  if (n >= 2) {
    TValue m = stack(L)[1];
    top(L) = 0;
    pfk_throw(L, &m);
  }
  top(L) = 0;
  pfk_throw_msg(L, "assertion failed!");
}

/* select(op, ...) */
static int l_select(lua_State *L) {
  int n = top(L);
  TValue *p = (n > 0) ? stack(L) : NULL;
  if (p && p->tag == LUA_TSTRING && p->u.s->len > 0 && p->u.s->data[0] == '#') {
    int count = n - 1;
    top(L) = 0;
    setnvalue(res(L, 0), (lua_Number)count);
    top(L) = 1;
    return 1;
  }
  int k = (p && p->tag == LUA_TNUMBER) ? (int)p->u.n : 1;
  if (k < 1) k = 1;
  int count = n - k;
  if (count < 0) count = 0;
  /* shift results to [0..count) */
  for (int i = 0; i < count; i++)
    stack(L)[i] = stack(L)[k + i];
  top(L) = count;
  return count;
}

/* unpack(t [, i [, j]]) */
static int l_unpack(lua_State *L) {
  TValue *t = arg(L, 0);
  if (!t || t->tag != LUA_TTABLE) {
    top(L) = 0;
    return 0;
  }
  /* BUGFIX: used nasize (array capacity) and read t's slots after
   * overwriting stack[0..] (which held t itself) — returned nil. */
  TValue tv = *t;
  int n = table_len(L, &tv);
  if (n > 200) n = 200;
  TValue vals[200];
  for (int i = 0; i < n; i++) {
    TValue k; setnvalue(&k, (lua_Number)(i + 1));
    table_get(L, tv.u.tab, &k, &vals[i]);
  }
  top(L) = 0;
  for (int i = 0; i < n; i++) *res(L, i) = vals[i];
  top(L) = n;
  return n;
}

/* setmetatable(t, mt) */
static int l_setmetatable(lua_State *L) {
  TValue *t = arg(L, 0);
  TValue *mt = arg(L, 1);
  if (t && t->tag == LUA_TTABLE && mt && mt->tag == LUA_TTABLE)
    t->u.tab->metatable = mt->u.tab;
  top(L) = 0;
  return 0;
}

/* getmetatable(t) */
static int l_getmetatable(lua_State *L) {
  TValue *t = arg(L, 0);
  top(L) = 0;
  if (t && t->tag == LUA_TTABLE && t->u.tab->metatable) {
    settabvalue(res(L, 0), t->u.tab->metatable);
    top(L) = 1;
    return 1;
  }
  setnilvalue(res(L, 0));
  top(L) = 1;
  return 1;
}

/* collectgarbage() */
static int l_collectgarbage(lua_State *L) {
  top(L) = 0;
  setnvalue(res(L, 0), 0);
  top(L) = 1;
  return 1;
}

/* rawget(t, k) */
static int l_rawget(lua_State *L) {
  TValue *t = arg(L, 0);
  TValue *k = arg(L, 1);
  top(L) = 0;
  if (!t || t->tag != LUA_TTABLE || !k) {
    setnilvalue(res(L, 0));
    top(L) = 1;
    return 1;
  }
  TValue val;
  table_get(L, t->u.tab, k, &val);
  *res(L, 0) = val;
  top(L) = 1;
  return 1;
}

/* rawset(t, k, v) */
static int l_rawset(lua_State *L) {
  TValue *t = arg(L, 0);
  TValue *k = arg(L, 1);
  TValue *v = arg(L, 2);
  top(L) = 0;
  if (t && t->tag == LUA_TTABLE && k && v)
    table_set(L, t->u.tab, k, v);
  if (t) *res(L, 0) = *t;
  else setnilvalue(res(L, 0));
  top(L) = 1;
  return 1;
}

/* rawequal(a, b) */
static int l_rawequal(lua_State *L) {
  TValue *a = arg(L, 0);
  TValue *b = arg(L, 1);
  top(L) = 0;
  setbvalue(res(L, 0), (a && b && values_equal(a, b)) ? 1 : 0);
  top(L) = 1;
  return 1;
}

/* loadstring(s) */
static int l_loadstring(lua_State *L) {
  TValue *p = arg(L, 0);
  top(L) = 0;
  if (!p || p->tag != LUA_TSTRING) {
    setnilvalue(res(L, 0));
    setstrvalue(res(L, 1), intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  setstrvalue(res(L, 0), p->u.s);
  setstrvalue(res(L, 1), intern_string(L, "loadstring not implemented", 25));
  top(L) = 2;
  return 2;
}

/* load(s [, name]) */
static int l_load(lua_State *L) {
  TValue *p = arg(L, 0);
  top(L) = 0;
  if (!p || p->tag != LUA_TSTRING) {
    setnilvalue(res(L, 0));
    setstrvalue(res(L, 1), intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  setstrvalue(res(L, 0), p->u.s);
  setstrvalue(res(L, 1), intern_string(L, "load not implemented", 22));
  top(L) = 2;
  return 2;
}

/* ---------- PFK sugar helpers ---------- */

/* Sugar operator: `x := expr`  desugars to:  local x = expr
 *  Implemented as a C helper the compiler can call when it sees
 *  the := token.  For now, register the helper so it is callable
 *  from PFK scripts as `pfk_local(name, value)`. */
static int l_pfkglobal(lua_State *L) {
  TValue *name = arg(L, 0);
  TValue *val  = arg(L, 1);
  top(L) = 0;
  if (name && name->tag == LUA_TSTRING && val) {
    T_String *ks = name->u.s;
    TValue key; setstrvalue(&key, ks);
    table_set(L, L->gtable, &key, val);
  }
  return 0;
}

/* ---------- push a C function value ---------- */
void lua_pushcfunction_stub(lua_State *L, lua_CFunction f) {
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.f = f;
  cl->u.c.nup = 0;
  cl->u.c.upval = NULL;
  int cur = top(L);
  if (cur + 1 >= L->thread.stacksize) {
    L->thread.stacksize *= 2;
    L->thread.stack = (TValue *)realloc(L->thread.stack,
                                        sizeof(TValue) * L->thread.stacksize);
  }
  top(L)++;
  setclvalue(stack(L) + top(L), cl);
}

/* ---------- register ---------- */
extern int m_abs(lua_State *L);  /* defined in lmathlib.c */

void luaopen_base(lua_State *L) {
  set_cfunc_global(L, "print", l_print);
  set_cfunc_global(L, "type", l_type);
  set_cfunc_global(L, "tostring", l_tostring);
  set_cfunc_global(L, "tonumber", l_tonumber);
  set_cfunc_global(L, "pairs", l_pairs);
  set_cfunc_global(L, "ipairs", l_ipairs);
  set_cfunc_global(L, "next", l_next);
  set_cfunc_global(L, "pcall", l_pcall);
  set_cfunc_global(L, "xpcall", l_xpcall);
  set_cfunc_global(L, "error", l_error);
  set_cfunc_global(L, "assert", l_assert);
  set_cfunc_global(L, "select", l_select);
  set_cfunc_global(L, "unpack", l_unpack);
  set_cfunc_global(L, "setmetatable", l_setmetatable);
  set_cfunc_global(L, "getmetatable", l_getmetatable);
  set_cfunc_global(L, "collectgarbage", l_collectgarbage);
  set_cfunc_global(L, "rawget", l_rawget);
  set_cfunc_global(L, "rawset", l_rawset);
  set_cfunc_global(L, "rawequal", l_rawequal);
  set_cfunc_global(L, "loadstring", l_loadstring);
  set_cfunc_global(L, "load", l_load);

  /* PFK sugar helpers */
  set_cfunc_global(L, "pfkglobal", l_pfkglobal);

  /* Register a few top-level aliases for the most common stdlib helpers
   * so that simple scripts can call them without going through a table
   * field access (which still relies on the stdlib sub-table plumbing).
   * These are convenience aliases; the canonical form is `math.abs`,
   * `string.upper`, etc. */
  set_cfunc_global(L, "abs", m_abs);
  set_num_global(L, "pi", M_PI);

  /* _VERSION and _G */
  set_str_global(L, "_VERSION", PFK_VERSION);
  set_global_val(L, "_G", &(TValue){ .tag = LUA_TTABLE, .u.tab = L->gtable });

  (void)get_global_val;
}
