/* ltable.c — table get/set/iterate over array + hash parts. */
#include "lcore.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>

/* ---- table-key canonicalisation helpers (T1/T2/T3; shared with lstate) ---- */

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

/* ensure hash part exists */
static void ensure_hash(T_Table *t) {
  if (t->hash && t->nhsize > 0) return;
  int ns = 4;
  t->hash = (T_Node *)malloc(sizeof(T_Node) * ns);
  for (int i = 0; i < ns; i++) {
    setnilvalue(&t->hash[i].key);
    setnilvalue(&t->hash[i].val);
  }
  t->nhsize = ns;
}

void lua_newtable(lua_State *L) {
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
  top(L)++;
  StkId p = stack(L) + top(L);
  settabvalue(p, t);
}

/* rawget: push t[key] for a table at 'index' where key is on stack top */
void lua_rawget(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  TValue key = *(stack(L) + top(L));
  top(L)--;                 /* pop key */
  top(L)++;                 /* push result slot */
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t || key.tag == LUA_TNIL || key_is_nan(&key)) return;
  TValue v;
  table_get(L, t, &key, &v);     /* T1/T2 canonical lookup */
  *p = v;
}

void lua_rawset(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  TValue val = *(stack(L) + top(L) - 1);
  TValue key = *(stack(L) + top(L) - 2);
  top(L)--;
  if (!t) return;
  table_set(L, t, &key, &val);   /* T1/T2/T3 + grows hash (T6) */
}

void lua_rawgeti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  top(L)++;
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t) return;
  TValue key, v;
  setnvalue(&key, (lua_Number)n);
  table_get(L, t, &key, &v);
  *p = v;
}

void lua_rawseti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  TValue val = *(stack(L) + top(L) - 1);
  top(L)--;
  if (!t) return;
  TValue key;
  setnvalue(&key, (lua_Number)n);
  table_set(L, t, &key, &val);
}

/* generic get/set */
void lua_getfield(lua_State *L, int index, const char *k) {
  T_String *s = intern_string(L, k, (unsigned int)strlen(k));
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  top(L)++;
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t) return;
  ensure_hash(t);
  TValue key;
  setstrvalue(&key, s);
  TValue val;
  table_get(L, t, &key, &val);
  *p = val;
}

void lua_setfield(lua_State *L, int index, const char *k) {
  T_String *s = intern_string(L, k, (unsigned int)strlen(k));
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  top(L)--;
  if (!t) return;
  ensure_hash(t);
  TValue key;
  setstrvalue(&key, s);
  table_set(L, t, &key, val);
}

/* make sure stack slots [0..need) exist */
static int ensure_stack(lua_State *L, int need) {
  if (need <= L->thread.stacksize) return 1;
  int ns = L->thread.stacksize ? L->thread.stacksize : 16;
  while (ns < need) ns *= 2;
  TValue *s = (TValue *)realloc(L->thread.stack, sizeof(TValue) * (size_t)ns);
  if (!s) return 0;
  for (int i = L->thread.stacksize; i < ns; i++) setnilvalue(&s[i]);
  L->thread.stack = s;
  L->thread.stacksize = ns;
  return 1;
}

/* iteration: array part, then hash part (T5).
 * Position space: 0..nasize-1 = array slots, nasize+j = hash slot j.
 * The previous key is located exactly (array index or the hash slot that
 * holds an equal key) and iteration resumes from the following position,
 * so every live key is visited exactly once and the loop terminates. */
int lua_next(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  TValue key = *(stack(L) + top(L));
  if (!t) return 0;

  pthread_mutex_lock(&pfk_shared_state_lock);
  int pos;                                 /* next position to examine */
  if (key.tag == LUA_TNIL) {
    pos = 0;
  } else {
    int ai = key_array_index(&key);
    if (ai >= 1 && ai <= t->nasize) {
      pos = ai;                            /* array slot ai-1 done */
    } else {
      int found = -1;
      for (int j = 0; j < t->nhsize; j++)
        if (values_equal(&t->hash[j].key, &key)) { found = j; break; }
      if (found < 0) { pthread_mutex_unlock(&pfk_shared_state_lock); return 0; }
      pos = t->nasize + found + 1;
    }
  }

  TValue rk, rv;
  int ok = 0;
  for (; pos < t->nasize; pos++) {
    if (t->array[pos].tag != LUA_TNIL) {
      setnvalue(&rk, (lua_Number)(pos + 1));
      rv = t->array[pos];
      ok = 1;
      break;
    }
  }
  if (!ok) {
    for (int j = pos - t->nasize; j >= 0 && j < t->nhsize; j++) {
      T_Node *n = &t->hash[j];
      if (n->key.tag != LUA_TNIL && n->val.tag != LUA_TNIL) {
        rk = n->key; rv = n->val; ok = 1;
        break;
      }
    }
  }
  pthread_mutex_unlock(&pfk_shared_state_lock);
  if (!ok) return 0;
  if (!ensure_stack(L, top(L) + 3)) return 0;
  *(stack(L) + top(L) + 1) = rk;
  *(stack(L) + top(L) + 2) = rv;
  top(L) += 2;
  return 1;
}

/* rawgetp / rawsetp (light userdata keys) */
void lua_rawgetp(lua_State *L, int index, const void *p) {
  TValue key;
  setpvalue(&key, (void*)p);
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  top(L)++;
  StkId out = stack(L) + top(L);
  setnilvalue(out);
  if (!t) return;
  ensure_hash(t);
  int h = (int)(((unsigned)(uintptr_t)(void*)p * 2654435761u) % t->nhsize);
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (n->key.tag == LUA_TNIL) { setnilvalue(out); return; }
    if (n->key.tag == LUA_TLIGHTUSERDATA && n->key.u.ptr == (void*)p) {
      *out = n->val; return;
    }
  }
  setnilvalue(out);
}

void lua_rawsetp(lua_State *L, int index, const void *p) {
  TValue key;
  setpvalue(&key, (void*)p);
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  top(L)--;
  if (!t) return;
  ensure_hash(t);
  int h = (int)(((unsigned)(uintptr_t)(void*)p * 2654435761u) % t->nhsize);
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (n->key.tag == LUA_TNIL) {
      n->key = key;
      n->val = *val;
      return;
    }
    if (n->key.tag == LUA_TLIGHTUSERDATA && n->key.u.ptr == (void*)p) {
      n->val = *val;
      return;
    }
  }
}
