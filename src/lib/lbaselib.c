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
    /* BUGFIX (ASan stack-buffer-overflow): strings >= 64 bytes were
     * memcpy'd into buf[64].  A string is already interned: return it. */
    T_String *s = p->u.s;
    top(L) = 0;
    setstrvalue(res(L, 0), s);
    top(L) = 1;
    return 1;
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
/* FEATURE: load(s) / loadstring(s) return a callable chunk function
 * (were stubs returning the source string). */
static int l_load(lua_State *L) {
  TValue *p = arg(L, 0);
  T_String *s = (p && p->tag == LUA_TSTRING) ? p->u.s : NULL;
  top(L) = 0;
  if (!s) {
    setnilvalue(res(L, 0));
    setstrvalue(res(L, 1), intern_string(L, "load: source must be a string", 29));
    top(L) = 2;
    return 2;
  }
  T_Closure *cl = pfk_compile_closure(L, s->data, s->len, "=load");
  if (!cl) {
    setnilvalue(res(L, 0));
    setstrvalue(res(L, 1), intern_string(L, "load: compile error", 19));
    top(L) = 2;
    return 2;
  }
  setclvalue(res(L, 0), cl);
  top(L) = 1;
  return 1;
}
static int l_loadstring(lua_State *L) { return l_load(L); }

/* Read a whole file; returns malloc'd buffer or NULL. */
static char *read_file_all(const char *path, size_t *outlen) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz < 0 || sz > (64L << 20)) { fclose(f); return NULL; }
  fseek(f, 0, SEEK_SET);
  char *buf = (char *)malloc((size_t)sz + 1);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[got] = 0;
  *outlen = got;
  return buf;
}

/* Run closure `cl` (0 args) protected; on error re-raise. Results are
 * left in stack[0..n). */
static int run_chunk(lua_State *L, T_Closure *cl) {
  top(L) = 0;
  setclvalue(&stack(L)[0], cl);
  top(L) = 1;
  int r = pfk_pcall_staged(L, 0);
  if (stack(L)[0].tag == LUA_TBOOLEAN && !stack(L)[0].u.b) {
    TValue e = stack(L)[1];
    top(L) = 0;
    pfk_throw(L, &e);
  }
  /* drop the leading `true` */
  for (int i = 1; i < r; i++) stack(L)[i - 1] = stack(L)[i];
  top(L) = r - 1;
  return r - 1;
}

/* FEATURE: dofile(path) — compile and run a file, return its results. */
static int l_dofile(lua_State *L) {
  TValue *p = arg(L, 0);
  if (!p || p->tag != LUA_TSTRING) { top(L) = 0; pfk_throw_msg(L, "dofile: path must be a string"); }
  char path[1024];
  snprintf(path, sizeof(path), "%s", p->u.s->data);
  size_t len;
  char *src = read_file_all(path, &len);
  if (!src) {
    char m[1100];
    snprintf(m, sizeof(m), "cannot open file '%s'", path);
    top(L) = 0;
    pfk_throw_msg(L, m);
  }
  T_Closure *cl = pfk_compile_closure(L, src, len, strdup(path));
  /* source text must outlive the proto only for names; constants are
   * interned, so the buffer can be freed. */
  free(src);
  if (!cl) { top(L) = 0; pfk_throw_msg(L, "dofile: compile error"); }
  return run_chunk(L, cl);
}

/* FEATURE: require(name) — Lua-style module loader.
 *   Search: ./NAME.pfk, ./NAME/init.pfk, then each `;`-separated
 *   template in package.path / PFK_PATH (`?` replaced by NAME, with
 *   dots in NAME mapped to '/').  Result cached in package.loaded[name]
 *   (a module returning nothing caches `true`).  Cycles raise an error
 *   instead of recursing forever. */
static T_Table *get_subtable(lua_State *L, T_Table *t, const char *name) {
  TValue k, v;
  setstrvalue(&k, intern_string(L, name, (unsigned int)strlen(name)));
  table_get(L, t, &k, &v);
  if (v.tag == LUA_TTABLE) return v.u.tab;
  return NULL;
}
static int l_require(lua_State *L) {
  TValue *p = arg(L, 0);
  if (!p || p->tag != LUA_TSTRING) { top(L) = 0; pfk_throw_msg(L, "require: module name must be a string"); }
  T_String *modname = p->u.s;
  T_Table *pkg = get_subtable(L, L->gtable, "package");
  T_Table *loaded = pkg ? get_subtable(L, pkg, "loaded") : NULL;
  TValue key; setstrvalue(&key, modname);
  if (loaded) {
    TValue cached; table_get(L, loaded, &key, &cached);
    if (cached.tag != LUA_TNIL) {
      if (cached.tag == LUA_TLIGHTUSERDATA) {
        char m[300];
        snprintf(m, sizeof(m), "require: loop detected while loading module '%s'", modname->data);
        top(L) = 0;
        pfk_throw_msg(L, m);
      }
      top(L) = 0; *res(L, 0) = cached; top(L) = 1; return 1;
    }
  }
  char rel[512];
  snprintf(rel, sizeof(rel), "%s", modname->data);
  for (char *q = rel; *q; q++) if (*q == '.') *q = '/';
  /* template list: package.path, else PFK_PATH, else default */
  const char *tpl = NULL;
  if (pkg) {
    TValue pk, pv; setstrvalue(&pk, intern_string(L, "path", 4));
    table_get(L, pkg, &pk, &pv);
    if (pv.tag == LUA_TSTRING) tpl = pv.u.s->data;
  }
  if (!tpl) tpl = getenv("PFK_PATH");
  if (!tpl) tpl = "./?.pfk;./?/init.pfk;./?.lua";
  char path[1024];
  char *src = NULL; size_t len = 0;
  const char *s = tpl;
  while (*s && !src) {
    const char *e = strchr(s, ';');
    size_t seglen = e ? (size_t)(e - s) : strlen(s);
    size_t o = 0;
    for (size_t i = 0; i < seglen && o + 1 < sizeof(path); i++) {
      if (s[i] == '?') {
        size_t rl = strlen(rel);
        if (o + rl + 1 >= sizeof(path)) break;
        memcpy(path + o, rel, rl); o += rl;
      } else path[o++] = s[i];
    }
    path[o] = 0;
    if (o) src = read_file_all(path, &len);
    s = e ? e + 1 : s + seglen;
  }
  if (!src) {
    char m[700];
    snprintf(m, sizeof(m), "module '%s' not found (searched: %s)", modname->data, tpl);
    top(L) = 0;
    pfk_throw_msg(L, m);
  }
  T_Closure *cl = pfk_compile_closure(L, src, len, strdup(path));
  free(src);
  if (!cl) { top(L) = 0; pfk_throw_msg(L, "require: compile error"); }
  /* mark as loading (sentinel) for cycle detection */
  if (loaded) {
    TValue sent; sent.tag = LUA_TLIGHTUSERDATA; sent.u.tab = NULL;
    table_set(L, loaded, &key, &sent);
  }
  int n = run_chunk(L, cl);
  TValue result;
  if (n >= 1 && stack(L)[0].tag != LUA_TNIL) result = stack(L)[0];
  else setbvalue(&result, 1);
  if (loaded) table_set(L, loaded, &key, &result);
  top(L) = 0;
  *res(L, 0) = result;
  top(L) = 1;
  return 1;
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


/* BRRR: extra top-level aliases for frequently used math/string helpers */
extern int m_deg(lua_State *L);
extern int m_rad(lua_State *L);
extern int m_clamp(lua_State *L);
extern int m_max(lua_State *L);
extern int m_gcd(lua_State *L);
extern int m_lcm(lua_State *L);
extern int m_min(lua_State *L);
extern int m_random(lua_State *L);
/* Type-check builtins */
static int l_isnumber(lua_State *L){
 TValue *p=arg(L,0); int ok=p&&p->tag==LUA_TNUMBER;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
static int l_isstring(lua_State *L){
 TValue *p=arg(L,0); int ok=p&&p->tag==LUA_TSTRING;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
static int l_isboolean(lua_State *L){
 TValue *p=arg(L,0); int ok=p&&p->tag==LUA_TBOOLEAN;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
static int l_isnil(lua_State *L){
 TValue *p=arg(L,0); int ok=!p||p->tag==LUA_TNIL;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
static int l_isfunction(lua_State *L){
 TValue *p=arg(L,0); int ok=p&&p->tag==LUA_TFUNCTION;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
static int l_istable(lua_State *L){
 TValue *p=arg(L,0); int ok=p&&p->tag==LUA_TTABLE;
 top(L)=0; setbvalue(res(L,0),ok); top(L)=1; return 1;
}
/* shallowcopy(t) -> new table with same entries (top-level copy only) */
static int l_shallowcopy(lua_State *L){
 TValue *p=arg(L,0);
 if(!p||p->tag!=LUA_TTABLE){top(L)=0;setnilvalue(res(L,0));top(L)=1;return 1;}
 T_Table *src=p->u.tab;
 T_Table *dst=(T_Table*)malloc(sizeof(T_Table));
 memset(dst,0,sizeof(*dst));
 dst->array=(TValue*)calloc(src->nasize?src->nasize:1,sizeof(TValue));
 dst->nasize=src->nasize;
 for(int i=0;i<src->nasize;i++) dst->array[i]=src->array[i];
 dst->hash=(T_Node*)calloc(src->nhsize?src->nhsize:8,sizeof(T_Node));
 dst->nhsize=src->nhsize?src->nhsize:8;
 for(int i=0;i<dst->nhsize;i++){
  if(i<src->nhsize){dst->hash[i].key=src->hash[i].key; dst->hash[i].val=src->hash[i].val;}
  else{setnilvalue(&dst->hash[i].key); setnilvalue(&dst->hash[i].val);}
 }
 dst->metatable=NULL;
 top(L)=0; settabvalue(res(L,0),dst); top(L)=1; return 1;
}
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
  set_cfunc_global(L, "dofile", l_dofile);
  set_cfunc_global(L, "isnumber", l_isnumber);
  set_cfunc_global(L, "isstring", l_isstring);
  set_cfunc_global(L, "isboolean", l_isboolean);
  set_cfunc_global(L, "isnil", l_isnil);
  set_cfunc_global(L, "isfunction", l_isfunction);
  set_cfunc_global(L, "istable", l_istable);
  set_cfunc_global(L, "shallowcopy", l_shallowcopy);
  set_cfunc_global(L, "require", l_require);
  {
    /* package = { loaded = {}, path = PFK_PATH or default } */
    TValue pk, pv, lk, lv, ptk, ptv;
    T_Table *pkg = (T_Table *)calloc(1, sizeof(T_Table));
    T_Table *ld = (T_Table *)calloc(1, sizeof(T_Table));
    settabvalue(&pv, pkg);
    settabvalue(&lv, ld);
    setstrvalue(&pk, intern_string(L, "package", 7));
    setstrvalue(&lk, intern_string(L, "loaded", 6));
    table_set(L, pkg, &lk, &lv);
    const char *pp = getenv("PFK_PATH");
    if (!pp) pp = "./?.pfk;./?/init.pfk;./?.lua";
    setstrvalue(&ptk, intern_string(L, "path", 4));
    setstrvalue(&ptv, intern_string(L, pp, (unsigned int)strlen(pp)));
    table_set(L, pkg, &ptk, &ptv);
    table_set(L, L->gtable, &pk, &pv);
  }

  /* PFK sugar helpers */
  set_cfunc_global(L, "pfkglobal", l_pfkglobal);

  /* Register a few top-level aliases for the most common stdlib helpers
   * so that simple scripts can call them without going through a table
   * field access (which still relies on the stdlib sub-table plumbing).
   * These are convenience aliases; the canonical form is `math.abs`,
   * `string.upper`, etc. */
  set_cfunc_global(L, "abs", m_abs);
  set_num_global(L, "pi", M_PI);

  /* extra math aliases */
  set_cfunc_global(L, "deg", m_deg);
  set_cfunc_global(L, "rad", m_rad);
  set_cfunc_global(L, "clamp", m_clamp);
  set_cfunc_global(L, "gcd", m_gcd);
  set_cfunc_global(L, "lcm", m_lcm);

  /* _VERSION and _G */
  set_str_global(L, "_VERSION", PFK_VERSION);
  set_global_val(L, "_G", &(TValue){ .tag = LUA_TTABLE, .u.tab = L->gtable });

  (void)get_global_val;
}
