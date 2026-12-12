/* lstate.c — state lifecycle, allocation, string interning. */
#include "lcore.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>

/* extern standard library openers */
extern void luaopen_base(lua_State *L);
extern void luaopen_string(lua_State *L);
extern void luaopen_math(lua_State *L);
extern void luaopen_table(lua_State *L);
extern void luaopen_os(lua_State *L);
extern void luaopen_io(lua_State *L);
extern void luaopen_coroutine(lua_State *L);
extern void luaopen_utf8(lua_State *L);
extern void luaopen_debug(lua_State *L);
extern void luaopen_crypto(lua_State *L);

static void *lua_alloc(void *ud, void *block, size_t osize, size_t nsize) {
  (void)ud; (void)osize;
  if (nsize == 0) { free(block); return NULL; }
  if (block == NULL) return malloc(nsize);
  return realloc(block, nsize);
}

static T_Table *new_table(int nasize, int nhsize) {
  T_Table *t = (T_Table *)malloc(sizeof(T_Table));
  memset(t, 0, sizeof(*t));
  t->array = (TValue *)malloc(sizeof(TValue) * (nasize ? nasize : 1));
  t->nasize = nasize;
  for (int i = 0; i < (nasize ? nasize : 1); i++) setnilvalue(&t->array[i]);
  t->hash = (T_Node *)malloc(sizeof(T_Node) * (nhsize ? nhsize : 1));
  t->nhsize = nhsize ? nhsize : 1;
  for (int i = 0; i < t->nhsize; i++) {
    setnilvalue(&t->hash[i].key);
    setnilvalue(&t->hash[i].val);
  }
  t->metatable = NULL;
  return t;
}

T_String *intern_string(lua_State *L, const char *s, unsigned int len) {
  /*
   * All goroutine workers share the parent state's strpool.  Mutating the
   * chained bucket list (ns->next = head) is racy when two workers
   * intern the same/new string concurrently.  Serialize on the global
   * shared-state lock (a no-op in single-threaded main, but protects the
   * shared pool under the M:N pool).
   */
  if (pfk_pool_active) pthread_mutex_lock(&pfk_shared_state_lock);
  unsigned int h = 2166136261u;
  for (unsigned int i = 0; i < len; i++) {
    h ^= (unsigned char)s[i];
    h = h * 16777619u;
  }
  int bucket = (int)(h & ((unsigned int)(L->strpoolsize - 1)));
  for (T_String *cur = L->strpool[bucket]; cur; cur = cur->next) {
    if (cur->len == len && memcmp(cur->data, s, len) == 0) {
      if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
      return cur;
    }
  }
  T_String *ns = (T_String *)malloc(sizeof(T_String) + len + 1);
  memcpy(ns->data, s, len);
  ns->data[len] = 0;
  ns->len = len;
  ns->hash = h;
  ns->next = L->strpool[bucket];
  L->strpool[bucket] = ns;
  if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
  return ns;
}

/* compare two values for == */
__attribute__((always_inline, hot)) int values_equal(const TValue *a, const TValue *b) {
  if (a->tag != b->tag) return 0;
  switch (a->tag) {
    case LUA_TNIL: return 1;
    case LUA_TNUMBER: return a->u.n == b->u.n;
    case LUA_TBOOLEAN: return a->u.b == b->u.b;
    case LUA_TSTRING:
      if (a->u.s == b->u.s) return 1;
      return a->u.s->len == b->u.s->len &&
             memcmp(a->u.s->data, b->u.s->data, a->u.s->len) == 0;
    case LUA_TTABLE: return a->u.tab == b->u.tab;
    case LUA_TFUNCTION: return a->u.cl == b->u.cl;
    case LUA_TLIGHTUSERDATA: return a->u.ptr == b->u.ptr;
    case LUA_TUSERDATA:      return a->u.ptr == b->u.ptr;   /* T8 */
    case LUA_TTHREAD:        return a->u.ptr == b->u.ptr;   /* T8 */
    default: return 0;
  }
}

/* ---- key canonicalisation helpers (T1/T2/T3) ---- */

/* 1 if number key is NaN */
static int key_is_nan(const TValue *k) {
  return k->tag == LUA_TNUMBER && k->u.n != k->u.n;
}

/* If key is an integral number in [1, INT_MAX] return it, else 0. */
static int key_array_index(const TValue *k) {
  if (k->tag != LUA_TNUMBER) return 0;
  double d = k->u.n;
  if (!(d >= 1.0 && d <= 2147483647.0)) return 0;   /* also rejects NaN */
  if (d != (double)(long long)d) return 0;
  return (int)d;
}

/* Hash of any non-nil, non-NaN key. */
static unsigned key_hash(const TValue *k) {
  switch (k->tag) {
    case LUA_TSTRING: {
      /* FNV-1a recompute to avoid stale/corrupt hash on string objects. */
      unsigned h = 2166136261u;
      for (unsigned i = 0; i < k->u.s->len; i++) {
        h ^= (unsigned char)k->u.s->data[i];
        h = h * 16777619u;
      }
      return h;
    }


    case LUA_TNUMBER: {
      double d = k->u.n;
      unsigned long long b;
      if (d >= -9.0e18 && d <= 9.0e18 && d == (double)(long long)d) {
        b = (unsigned long long)(long long)d;      /* -0.0 and 0.0 agree */
      } else {
        memcpy(&b, &d, sizeof b);
      }
      b ^= b >> 33; b *= 0xff51afd7ed558ccdULL; b ^= b >> 33;
      return (unsigned)b;
    }
    case LUA_TBOOLEAN: return k->u.b ? 1u : 2u;
    default: {
      unsigned long long b = (unsigned long long)(uintptr_t)k->u.ptr;
      b ^= b >> 33; b *= 0xff51afd7ed558ccdULL; b ^= b >> 33;
      return (unsigned)b;
    }
  }
}

/* nhsize is a power of two everywhere tables are created */
static int key_slot(const TValue *k, int nhsize) {
  return (int)(key_hash(k) & (unsigned)(nhsize - 1));
}

/* Grow/rehash the hash part to at least 'nhs' slots (dropping dead
 * nil-valued tombstones).  Returns 0 on allocation failure. */
static int hash_resize(T_Table *t, int nhs) {
  T_Node *nh = (T_Node *)calloc((size_t)nhs, sizeof(T_Node));
  if (!nh) return 0;
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *n = &t->hash[i];
    if (n->key.tag == LUA_TNIL || n->val.tag == LUA_TNIL) continue;
    int j = key_slot(&n->key, nhs);
    while (nh[j].key.tag != LUA_TNIL) j = (j + 1) & (nhs - 1);
    nh[j] = *n;
  }
  free(t->hash);
  t->hash = nh;
  t->nhsize = nhs;
  return 1;
}

/* Store into hash part (caller holds lock). */
static void hash_set(T_Table *t, const TValue *key, const TValue *val) {
  if (!t->hash || t->nhsize <= 0) {
    if (!hash_resize(t, 4)) return;
  }
  /* existing key anywhere (other writers may have used other probe starts) */
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *n = &t->hash[i];
    if (n->key.tag == LUA_TNIL) continue;
    if (n->key.tag != key->tag) continue;
    if (n->key.tag == LUA_TSTRING && n->key.u.s->len == key->u.s->len && memcmp(n->key.u.s->data, key->u.s->data, n->key.u.s->len) == 0) { n->val = *val; return; }
    if (values_equal(&n->key, key)) { t->hash[i].val = *val; return; }
  }

  if (val->tag == LUA_TNIL) return;          /* deleting a missing key */
  int h = key_slot(key, t->nhsize);
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (n->key.tag == LUA_TNIL) { n->key = *key; n->val = *val; return; }
  }
  /* full: grow and insert */
  int nhs = t->nhsize * 2; if (nhs < 8) nhs = 8;
  if (!hash_resize(t, nhs)) return;
  int j = key_slot(key, t->nhsize);
  while (t->hash[j].key.tag != LUA_TNIL) j = (j + 1) & (t->nhsize - 1);
  t->hash[j].key = *key;
  t->hash[j].val = *val;
}

/* Try to grow array part to cover index n (T3).  Returns 1 on success. */
static int array_grow(T_Table *t, int n) {
  long long limit = 2LL * (long long)t->nasize + 64;
  if ((long long)n > limit) return 0;                  /* too sparse */
  long long ns = t->nasize ? t->nasize : 1;
  while (ns < n) ns *= 2;
  if (ns > 2147483647LL) ns = 2147483647LL;
  if ((size_t)ns > ((size_t)-1) / sizeof(TValue)) return 0;
  TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * (size_t)ns);
  if (!na) return 0;
  t->array = na;
  for (long long i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
  int old = t->nasize;
  t->nasize = (int)ns;
  /* migrate integer keys now covered by the array out of the hash */
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *nd = &t->hash[i];
    if (nd->key.tag != LUA_TNUMBER || nd->val.tag == LUA_TNIL) continue;
    int k = key_array_index(&nd->key);
    if (k > old && k <= t->nasize) {
      t->array[k - 1] = nd->val;
      setnilvalue(&nd->val);              /* leave key as tombstone */
    }
  }
  return 1;
}

/* table get: result = t[key] */
void table_get(lua_State *L, T_Table *t, const TValue *key, TValue *result) {
  (void)L;
  setnilvalue(result);
  if (!t || key->tag == LUA_TNIL) return;
  if (key_is_nan(key)) return;                         /* T2 */
  /*
   * Hold the shared-state lock while reading: a concurrent worker may be
   * growing the hash (realloc) — reading hash/nhsize mid-grow is unsafe.
   */
  if (pfk_pool_active) pthread_mutex_lock(&pfk_shared_state_lock);
  int ai = key_array_index(key);                       /* T1 */
  if (ai >= 1 && ai <= t->nasize) {
    *result = t->array[ai - 1];
    if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
    return;
  }
  /* Scan the whole hash part: other writers (lua_raw*) may have placed a
   * key at a different probe start, so a full scan is the safe lookup. */
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *n = &t->hash[i];
    if (n->key.tag == LUA_TNIL) continue;
    if (n->key.tag != key->tag) continue;
    if (n->key.tag == LUA_TSTRING && n->key.u.s->len == key->u.s->len && memcmp(n->key.u.s->data, key->u.s->data, n->key.u.s->len) == 0) { *result = n->val; break; }
    if (values_equal(&n->key, key)) { *result = n->val; break; }
  }
  if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
}

/* table set: t[key] = val */
void table_set(lua_State *L, T_Table *t, const TValue *key, const TValue *val) {
  (void)L;
  if (!t || key->tag == LUA_TNIL) return;
  if (key_is_nan(key)) return;                         /* T2: ignore NaN key */
  /* Serialize every mutation on the global shared-state lock. */
  if (pfk_pool_active) pthread_mutex_lock(&pfk_shared_state_lock);
  int ai = key_array_index(key);                       /* T1 */
  if (ai >= 1) {
    if (ai <= t->nasize ||
        (val->tag != LUA_TNIL && array_grow(t, ai))) { /* T3 sparse guard */
      t->array[ai - 1] = *val;
      /* drop any stale hash copy of this key */
      for (int i = 0; i < t->nhsize; i++)
        if (values_equal(&t->hash[i].key, key)) setnilvalue(&t->hash[i].val);
      if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
      return;
    }
  }
  hash_set(t, key, val);
  if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock);
}

/* table length: a border of the array part (T4) */
int table_len(lua_State *L, const TValue *v) {
  (void)L;
  if (v->tag == LUA_TSTRING)
    return (int)v->u.s->len;
  if (v->tag == LUA_TTABLE) {
    T_Table *t = v->u.tab;
    if (!t || t->nasize <= 0 || !t->array) return 0;
    int n = t->nasize;
    if (t->array[n - 1].tag != LUA_TNIL) return n;     /* full array */
    if (t->array[0].tag == LUA_TNIL) return 0;
    /* invariant: array[lo-1] non-nil, array[hi-1] nil */
    int lo = 1, hi = n;
    while (hi - lo > 1) {
      int m = lo + (hi - lo) / 2;
      if (t->array[m - 1].tag == LUA_TNIL) hi = m; else lo = m;
    }
    return lo;
  }
  return 0;
}

lua_State *lua_newstate(lua_Alloc f, void *ud) {
  lua_State *L = (lua_State *)malloc(sizeof(lua_State));
  if (!L) return NULL;
  memset(L, 0, sizeof(*L));
  L->allocf = f ? f : lua_alloc;
  L->ud = ud;

  L->thread.stack = (TValue *)malloc(LUA_MINSTACK * sizeof(TValue));
  L->thread.stacksize = LUA_MINSTACK;
  L->thread.top = 0;
  L->thread.pc = NULL;
  L->thread.cur = NULL;
  L->thread.status = 0;

  L->registry = new_table(16, 4);
  L->gtable   = new_table(1, 32);
  L->strpoolsize = 16384;
  L->strpool = (T_String **)calloc((size_t)L->strpoolsize, sizeof(T_String *));

  L->inpcall = 0;
  L->pcalldepth = 0;
  L->hookmask = 0;
  L->nref = 1;
  return L;
}

lua_State *luaL_newstate(void) {
  lua_State *L = lua_newstate(NULL, NULL);
  if (!L) return NULL;

  /* registry slot 2 = _G */
  settabvalue(&L->registry->array[1], L->gtable);

  /* put _G in the global table so lookups work */
  T_String *gk = intern_string(L, "_G", 2);
  TValue key; setstrvalue(&key, gk);
  TValue val; settabvalue(&val, L->gtable);
  table_set(L, L->gtable, &key, &val);

  /* Register all standard libraries */
  luaopen_base(L);
  luaopen_string(L);
  luaopen_math(L);
  luaopen_table(L);
  luaopen_os(L);
  luaopen_io(L);
  luaopen_coroutine(L);
  luaopen_utf8(L);
  luaopen_debug(L);
  luaopen_crypto(L);

  L->thread.status = 0;
  return L;
}

void lua_close(lua_State *L) {
  if (!L) return;
  /* Join any live goroutines before freeing shared state. */
  pfk_go_shutdown();
  free(L->thread.stack);
  for (int i = 0; i < L->strpoolsize; i++) {
    T_String *c = L->strpool[i];
    while (c) { T_String *n = c->next; free(c); c = n; }
  }
  free(L->strpool);
  free(L->registry);
  free(L->gtable);
  free(L);
}

/* index resolution: positive => 1-based from base; negative => rel top */
StkId index2adr(lua_State *L, int index) {
  if (index > 0)
    return stack(L) + index - 1;
  else
    return stack(L) + top(L) + index;
}
