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
  pthread_mutex_lock(&pfk_shared_state_lock);
  unsigned int h = 2166136261u;
  for (unsigned int i = 0; i < len; i++) {
    h ^= (unsigned char)s[i];
    h = h * 16777619u;
  }
  int bucket = (int)(h & ((unsigned int)(L->strpoolsize - 1)));
  for (T_String *cur = L->strpool[bucket]; cur; cur = cur->next) {
    if (cur->len == len && memcmp(cur->data, s, len) == 0) {
      pthread_mutex_unlock(&pfk_shared_state_lock);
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
  pthread_mutex_unlock(&pfk_shared_state_lock);
  return ns;
}

/* compare two values for == */
int values_equal(const TValue *a, const TValue *b) {
  if (a->tag != b->tag) return 0;
  switch (a->tag) {
    case LUA_TNIL: return 1;
    case LUA_TNUMBER: return a->u.n == b->u.n;
    case LUA_TBOOLEAN: return a->u.b == b->u.b;
    case LUA_TSTRING: return a->u.s == b->u.s;
    case LUA_TTABLE: return a->u.tab == b->u.tab;
    case LUA_TFUNCTION: return a->u.cl == b->u.cl;
    case LUA_TLIGHTUSERDATA: return a->u.ptr == b->u.ptr;
    default: return 0;
  }
}

/* table get: result = t[key] */
void table_get(lua_State *L, T_Table *t, const TValue *key, TValue *result) {
  setnilvalue(result);
  if (!t || key->tag == LUA_TNIL) return;
  /*
   * Hold the shared-state lock while reading: a concurrent worker may be
   * growing the hash (realloc) — reading hash/nhsize mid-grow is unsafe.
   * Single-threaded use pays no contention (the lock is uncontended).
   */
  pthread_mutex_lock(&pfk_shared_state_lock);
  if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n >= 1 && n <= t->nasize) { *result = t->array[n - 1]; pthread_mutex_unlock(&pfk_shared_state_lock); return; }
  }
  /* hash part */
  int h;
  if (key->tag == LUA_TSTRING)
    h = (int)(key->u.s->hash % t->nhsize);
  else if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n < 0) n = -n;
    h = n % t->nhsize;
  } else {
    unsigned p = (unsigned)(uintptr_t)key->u.ptr;
    h = (int)((p * 2654435761u) % t->nhsize);
  }
  (void)h;
  /* Probe the whole hash array.  table_set() may store a key in a forward
   * slot (when the natural slot was occupied), so a correct lookup must scan
   * 0..nhsize.  Small tables, tiny constant cost. */
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *n = &t->hash[i];
    if (values_equal(&n->key, key)) { *result = n->val; pthread_mutex_unlock(&pfk_shared_state_lock); return; }
  }
  setnilvalue(result);
  pthread_mutex_unlock(&pfk_shared_state_lock);
}

/* table set: t[key] = val */
void table_set(lua_State *L, T_Table *t, const TValue *key, const TValue *val) {
  if (!t || key->tag == LUA_TNIL) return;
  /*
   * All goroutine workers share the parent's gtable.  Growing the array
   * (realloc) or the hash (realloc + rehash) is racy under concurrent
   * writes from different workers.  Serialize every mutation on the
   * global shared-state lock.
   */
  pthread_mutex_lock(&pfk_shared_state_lock);
  if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n >= 1) {
      if (n > t->nasize) {
        int ns = t->nasize ? t->nasize : 1;
        while (ns < n) ns *= 2;
        TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * ns);
        t->array = na;
        for (int i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
        t->nasize = ns;
      }
      t->array[n - 1] = *val;
      pthread_mutex_unlock(&pfk_shared_state_lock);
      return;
    }
  }
  /* hash part */
  int h;
  if (key->tag == LUA_TSTRING)
    h = (int)(key->u.s->hash % t->nhsize);
  else if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n < 0) n = -n;
    h = n % t->nhsize;
  } else {
    unsigned p = (unsigned)(uintptr_t)key->u.ptr;
    h = (int)((p * 2654435761u) % t->nhsize);
  }
  /* Linear probe from the natural slot.  On collision (same h, different
   * key) we must NOT overwrite the existing key — we keep probing to a
   * genuinely empty slot.  The old code stopped at the first nil, which
   * silently DROPPED new keys whenever their start slot was already
   * occupied (the bug behind missing globals like `math`/`string`). */
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (values_equal(&n->key, key)) {
      n->val = *val;
      pthread_mutex_unlock(&pfk_shared_state_lock);
      return;
    }
    if (n->key.tag == LUA_TNIL) {
      n->key = *key;
      n->val = *val;
      pthread_mutex_unlock(&pfk_shared_state_lock);
      return;
    }
  }
  /* hash part full: grow and reinsert all existing keys, then store the
   * new one.  The old "overwrite natural slot" path silently clobbered an
   * existing global (e.g. `print`) when nhsize was too small, which is
   * why all stdlib lookups broke. */
  int nhs = t->nhsize;
  while (nhs <= t->nhsize) nhs *= 2;   /* at least one extra slot */
  nhs = t->nhsize * 2; if (nhs < 8) nhs = 8;
  T_Node *nh = (T_Node *)calloc((size_t)nhs, sizeof(T_Node));
  for (int i = 0; i < t->nhsize; i++) {
    T_Node *n = &t->hash[i];
    if (n->key.tag == LUA_TNIL) continue;
    int hh;
    if (n->key.tag == LUA_TSTRING)
      hh = (int)(n->key.u.s->hash % nhs);
    else if (n->key.tag == LUA_TNUMBER) {
      int n2 = (int)n->key.u.n; if (n2 < 0) n2 = -n2;
      hh = n2 % nhs;
    } else {
      unsigned p2 = (unsigned)(uintptr_t)n->key.u.ptr;
      hh = (int)((p2 * 2654435761u) % nhs);
    }
    int j = hh;
    while (nh[j].key.tag != LUA_TNIL) j = (j + 1) & (nhs - 1);
    nh[j] = *n;
  }
  free(t->hash);
  t->hash = nh;
  t->nhsize = nhs;
  /* now store the new key in the grown table */
  {
    int hh;
    if (key->tag == LUA_TSTRING)
      hh = (int)(key->u.s->hash % nhs);
    else if (key->tag == LUA_TNUMBER) {
      int n2 = (int)key->u.n; if (n2 < 0) n2 = -n2;
      hh = n2 % nhs;
    } else {
      unsigned p2 = (unsigned)(uintptr_t)key->u.ptr;
      hh = (int)((p2 * 2654435761u) % nhs);
    }
    int j = hh;
    while (t->hash[j].key.tag != LUA_TNIL) j = (j + 1) & (nhs - 1);
    t->hash[j].key = *key;
    t->hash[j].val = *val;
  }
  pthread_mutex_unlock(&pfk_shared_state_lock);
}

/* table length */
int table_len(lua_State *L, const TValue *v) {
  if (v->tag == LUA_TSTRING)
    return (int)v->u.s->len;
  if (v->tag == LUA_TTABLE)
    return v->u.tab->nasize;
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
  L->strpoolsize = 1024;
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
