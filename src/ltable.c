/* ltable.c — table get/set/iterate over array + hash parts. */
#include "lcore.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>

/* grow array part to hold at least idx */
static void grow_array(T_Table *t, int idx) {
  if (idx <= t->nasize) return;
  int ns = t->nasize ? t->nasize : 1;
  while (ns < idx) ns *= 2;
  TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * ns);
  t->array = na;
  for (int i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
  t->nasize = ns;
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
  StkId key = stack(L) + top(L);
  top(L)--;                 /* pop key */
  top(L)++;                 /* push result slot */
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t || key->tag == LUA_TNIL) return;
  if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n >= 1 && n <= t->nasize) {
      *p = t->array[n - 1];
      if (p->tag == LUA_TNIL) setnilvalue(p);
      return;
    }
  }
  ensure_hash(t);
  int h;
  if (key->tag == LUA_TSTRING)
    h = (int)(key->u.s->hash % t->nhsize);
  else if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n < 0) n = -n;
    h = n % t->nhsize;
  } else {
    unsigned p2 = (unsigned)(uintptr_t)key->u.ptr;
    h = (int)((p2 * 2654435761u) % t->nhsize);
  }
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (n->key.tag == LUA_TNIL) { setnilvalue(p); return; }
    if (values_equal(&n->key, key)) { *p = n->val; return; }
  }
  setnilvalue(p);
}

void lua_rawset(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  StkId key = stack(L) + top(L) - 2;
  top(L)--;
  if (!t) return;
  if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n >= 1) {
      grow_array(t, n);
      t->array[n - 1] = *val;
      return;
    }
  }
  if (key->tag == LUA_TNIL) return;
  ensure_hash(t);
  int h;
  if (key->tag == LUA_TSTRING)
    h = (int)(key->u.s->hash % t->nhsize);
  else if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n < 0) n = -n;
    h = n % t->nhsize;
  } else {
    unsigned p2 = (unsigned)(uintptr_t)key->u.ptr;
    h = (int)((p2 * 2654435761u) % t->nhsize);
  }
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *n = &t->hash[idx];
    if (n->key.tag == LUA_TNIL) {
      n->key = *key;
      n->val = *val;
      return;
    }
    if (values_equal(&n->key, key)) {
      n->val = *val;
      return;
    }
  }
}

void lua_rawgeti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  top(L)++;
  StkId p = stack(L) + top(L);
  setnilvalue(p);
  if (!t) return;
  if (n >= 1 && n <= t->nasize) {
    *p = t->array[n - 1];
    if (p->tag == LUA_TNIL) setnilvalue(p);
    return;
  }
  ensure_hash(t);
  TValue key;
  setnvalue(&key, (lua_Number)n);
  int h = (int)(((n < 0) ? -(int)n : (int)n) % t->nhsize);
  for (int i = 0; i < t->nhsize; i++) {
    int idx = (h + i) & (t->nhsize - 1);
    T_Node *kn = &t->hash[idx];
    if (kn->key.tag == LUA_TNIL) { setnilvalue(p); return; }
    if (kn->key.tag == LUA_TNUMBER && kn->key.u.n == (lua_Number)n) {
      *p = kn->val; return;
    }
  }
  setnilvalue(p);
}

void lua_rawseti(lua_State *L, int index, lua_Integer n) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId val = stack(L) + top(L) - 1;
  top(L)--;
  if (!t || n < 1) return;
  grow_array(t, (int)n);
  t->array[n - 1] = *val;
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

/* iteration: array part, then hash part */
int lua_next(lua_State *L, int index) {
  StkId base = index2adr(L, index);
  T_Table *t = base->u.tab;
  StkId key = stack(L) + top(L);
  if (!t) return 0;

  int arr = 0;
  if (key->tag == LUA_TNUMBER) {
    int n = (int)key->u.n;
    if (n >= 1) arr = n;
  } else if (key->tag == LUA_TSTRING) {
    ensure_hash(t);
    int h = (int)(key->u.s->hash % t->nhsize);
    for (int i = 0; i < t->nhsize; i++) {
      int idx = (h + i) & (t->nhsize - 1);
      if (t->hash[idx].key.tag == LUA_TNIL) break;
      if (t->hash[idx].key.u.s == key->u.s) { arr = -(i + 1); break; }
    }
  } else {
    return 0;
  }

  /* continue array part */
  for (int i = arr + 1; i <= t->nasize; i++) {
    if (t->array[i - 1].tag != LUA_TNIL) {
      StkId kp = stack(L) + top(L) + 1;
      StkId vp = stack(L) + top(L) + 2;
      setnvalue(kp, (lua_Number)i);
      *vp = t->array[i - 1];
      top(L) += 2;
      return 1;
    }
  }
  /* hash part */
  ensure_hash(t);
  int start = (arr < 0) ? -arr - 1 : 0;
  for (int i = start; i < t->nhsize; i++) {
    if (t->hash[i].key.tag != LUA_TNIL) {
      StkId kp = stack(L) + top(L) + 1;
      StkId vp = stack(L) + top(L) + 2;
      *kp = t->hash[i].key;
      *vp = t->hash[i].val;
      top(L) += 2;
      return 1;
    }
  }
  return 0;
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
