/* ltablib.c — table standard library.
 *
 *  Provides: insert, remove, concat, sort, unpack, getn.
 */
#include "lcore.h"
#include "lua.h"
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

static void grow_array(T_Table *t, int idx) {
  if (idx <= t->nasize) return;
  int ns = t->nasize ? t->nasize : 1;
  while (ns < idx) ns *= 2;
  TValue *na = (TValue *)realloc(t->array, sizeof(TValue) * ns);
  t->array = na;
  for (int i = t->nasize; i < ns; i++) setnilvalue(&t->array[i]);
  t->nasize = ns;
}

/* insert(t, [pos,] value) */
/* BUGFIX: insert/remove/concat used t->nasize (array CAPACITY) as the
 * length, and insert(t, v) treated `v` (arg 2) as the position slot's
 * value only when 3 args were given; 2-arg insert read arg 3 = garbage.
 * All length math now uses the border (#t) and goes through
 * table_get/table_set so the array/hash invariants and lock hold. */
static int tlen(lua_State *L, StkId t) { return table_len(L, t); }
static void tget(lua_State *L, T_Table *tb, int i, TValue *out) {
  TValue k; setnvalue(&k, (lua_Number)i); table_get(L, tb, &k, out);
}
static void tset(lua_State *L, T_Table *tb, int i, const TValue *v) {
  TValue k; setnvalue(&k, (lua_Number)i); table_set(L, tb, &k, v);
}
static int t_insert(lua_State *L) {
  int nargs = top(L);
  TValue tv = stack(L)[0];
  TValue a1 = stack(L)[1];
  TValue a2 = stack(L)[2];
  top(L) = 0;
  if (tv.tag != LUA_TTABLE) return 0;
  T_Table *tb = tv.u.tab;
  int n = tlen(L, &tv);
  int p;
  TValue val;
  if (nargs >= 3) {
    p = (a1.tag == LUA_TNUMBER) ? (int)a1.u.n : n + 1;
    if (p < 1) p = 1;
    if (p > n + 1) p = n + 1;
    val = a2;
  } else {
    p = n + 1;
    val = a1;
  }
  (void)grow_array;
  for (int i = n; i >= p; i--) {
    TValue x; tget(L, tb, i, &x); tset(L, tb, i + 1, &x);
  }
  tset(L, tb, p, &val);
  return 0;
}

/* remove(t [, pos]) */
static int t_remove(lua_State *L) {
  int nargs = top(L);
  TValue tv = stack(L)[0];
  TValue pv = stack(L)[1];
  top(L) = 0;
  if (tv.tag != LUA_TTABLE) return 0;
  T_Table *tb = tv.u.tab;
  int n = tlen(L, &tv);
  int p = (nargs >= 2 && pv.tag == LUA_TNUMBER) ? (int)pv.u.n : n;
  if (n == 0 || p < 1 || p > n) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  TValue old; tget(L, tb, p, &old);
  for (int i = p; i < n; i++) {
    TValue x; tget(L, tb, i + 1, &x); tset(L, tb, i, &x);
  }
  TValue nil; setnilvalue(&nil);
  tset(L, tb, n, &nil);
  *stack(L) = old;
  top(L) = 1;
  return 1;
}

/* concat(t [, sep [, i [, j]]]) */
static int t_concat(lua_State *L) {
  StkId t = stack(L);
  StkId sep = stack(L) + 1;
  top(L) = 0;
  if (t->tag != LUA_TTABLE) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  T_Table *tb = t->u.tab;
  const char *seps = (sep->tag == LUA_TSTRING) ? sep->u.s->data : "";
  int seplen = (int)strlen(seps);
  /* BUGFIX: iterate the border (#t), not the array capacity (which
   * appended "nil" entries), and use a 32-byte number buffer: snprintf
   * into tmp[16] truncated 15+ digit numbers and memcpy'd the
   * UNtruncated length (stack over-read). */
  int n = tlen(L, t);
  size_t cap = 64, pos = 0;
  char *buf = (char *)malloc(cap);
  for (int i = 1; i <= n; i++) {
    TValue x; tget(L, tb, i, &x);
    char tmp[40];
    const char *piece; size_t pl;
    if (x.tag == LUA_TSTRING) { piece = x.u.s->data; pl = x.u.s->len; }
    else {
      int w;
      if (x.tag == LUA_TNUMBER) w = snprintf(tmp, sizeof(tmp), "%.14g", x.u.n);
      else if (x.tag == LUA_TBOOLEAN) w = snprintf(tmp, sizeof(tmp), "%s", x.u.b ? "true" : "false");
      else w = snprintf(tmp, sizeof(tmp), "nil");
      if (w < 0) w = 0;
      if (w >= (int)sizeof(tmp)) w = (int)sizeof(tmp) - 1;
      piece = tmp; pl = (size_t)w;
    }
    size_t need = pos + pl + (size_t)seplen + 1;
    if (need > cap) { while (cap < need) cap *= 2; buf = (char *)realloc(buf, cap); }
    if (i > 1) { memcpy(buf + pos, seps, (size_t)seplen); pos += (size_t)seplen; }
    memcpy(buf + pos, piece, pl); pos += pl;
  }
  buf[pos] = 0;
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)pos));
  free(buf);
  return 1;
}

/* sort(t [, comp]) */
static int qsort_cmp(const void *a, const void *b) {
  const TValue *va = (const TValue *)a;
  const TValue *vb = (const TValue *)b;
  if (va->tag == LUA_TNUMBER && vb->tag == LUA_TNUMBER)
    return (va->u.n > vb->u.n) - (va->u.n < vb->u.n);
  if (va->tag == LUA_TSTRING && vb->tag == LUA_TSTRING)
    return strcmp(va->u.s->data, vb->u.s->data);
  return 0;
}

static int t_sort(lua_State *L) {
  StkId t = stack(L);
  top(L) = 0;
  if (t->tag != LUA_TTABLE || t->u.tab->nasize < 2) return 0;
  T_Table *tb = t->u.tab;
  qsort(tb->array, tb->nasize, sizeof(TValue), qsort_cmp);
  return 0;
}


/* BRRR: extra table builtins */
static int t_pack(lua_State *L){
 int n0=top(L);
 T_Table *tb=(T_Table*)malloc(sizeof(T_Table));
 memset(tb,0,sizeof(*tb));
 tb->array=(TValue*)calloc(1,sizeof(TValue)); setnilvalue(&tb->array[0]);
 tb->nasize=0;
 tb->hash=(T_Node*)calloc(8,sizeof(T_Node)); tb->nhsize=8;
 tb->metatable=NULL;
 for(int i=0;i<n0;i++){
   int ns=1; while(ns<i+1)ns*=2;
   if(ns>tb->nasize){
     tb->array=(TValue*)realloc(tb->array,sizeof(TValue)*ns);
     for(int k=tb->nasize;k<ns;k++)setnilvalue(&tb->array[k]);
     tb->nasize=ns;
   }
   tb->array[i]=stack(L)[i];
 }
 TValue nk,nv,ks,kv;
 T_String *ns_=intern_string(L,"n",(unsigned int)1);
 T_String *pk_=intern_string(L,"pk",(unsigned int)2);
 setstrvalue(&nk,ns_); setnvalue(&nv,(lua_Number)n0);
 setstrvalue(&ks,pk_); settabvalue(&kv,tb);
 int j=0; for(;j<tb->nhsize;j++) if(tb->hash[j].key.tag==LUA_TSTRING&&tb->hash[j].key.u.s==ns_){tb->hash[j].val=nv;break;}
 if(j>=tb->nhsize){j=n0&7;for(int t2=0;t2<8;t2++){j&=tb->nhsize-1;if(tb->hash[j].key.tag==LUA_TNIL||tb->hash[j].key.u.s==ns_)break;}if(tb->hash[j].key.tag==LUA_TNIL||tb->hash[j].key.u.s==ns_){tb->hash[j].key=nk;tb->hash[j].val=nv;}}
 j=0; for(;j<tb->nhsize;j++) if(tb->hash[j].key.tag==LUA_TSTRING&&tb->hash[j].key.u.s==pk_){tb->hash[j].val=kv;break;}
 if(j>=tb->nhsize){j=(n0+1)&7;for(int t2=0;t2<8;t2++){j&=tb->nhsize-1;if(tb->hash[j].key.tag==LUA_TNIL||tb->hash[j].key.u.s==pk_)break;}if(tb->hash[j].key.tag==LUA_TNIL||tb->hash[j].key.u.s==pk_){tb->hash[j].key=ks;tb->hash[j].val=kv;}}
 top(L)=0; settabvalue(stack(L),tb); top(L)=1; return 1;
}
static int t_has(lua_State *L){
 TValue t=stack(L)[0],v=stack(L)[1]; int n0=top(L); top(L)=0;
 int ok=0;
 if(n0>=2&&t.tag==LUA_TTABLE){
  TValue out;
  table_get(L,t.u.tab,&v,&out);
  ok=(out.tag!=LUA_TNIL);
 }
 setbvalue(stack(L),ok); top(L)=1; return 1;
}
static int t_clear(lua_State *L){
 TValue t=stack(L)[0];
 if(t.tag==LUA_TTABLE&&t.u.tab){
  memset(t.u.tab->array,0,sizeof(TValue)*t.u.tab->nasize);
  for(int i=0;i<t.u.tab->nasize;i++)setnilvalue(&t.u.tab->array[i]);
  for(int i=0;i<t.u.tab->nhsize;i++){setnilvalue(&t.u.tab->hash[i].key);setnilvalue(&t.u.tab->hash[i].val);}
 }
 top(L)=0; return 0;
}
/* keys(t) -> {all keys, in iteration order} */
static int t_keys(lua_State *L){
 TValue tv=stack(L)[0]; int n0=top(L);
 int n=0; int cap=8;
 TValue *ks=(TValue*)malloc(sizeof(TValue)*cap); if(!ks){top(L)=0;setnilvalue(stack(L));top(L)=1;return 1;}
 if(tv.tag==LUA_TTABLE){
  T_Table *tb=tv.u.tab;
  for(int i=0;i<tb->nasize;i++) if(!isnil(&tb->array[i])){
    TValue k; setnvalue(&k,(lua_Number)(i+1));
    if(n>=cap){cap*=2;ks=(TValue*)realloc(ks,sizeof(TValue)*cap);}
    ks[n++]=k;
  }
  for(int i=0;i<tb->nhsize;i++) if(tb->hash[i].key.tag!=LUA_TNIL && tb->hash[i].val.tag!=LUA_TNIL){
    if(n>=cap){cap*=2;ks=(TValue*)realloc(ks,sizeof(TValue)*cap);}
    ks[n++]=tb->hash[i].key;
  }
 }
 T_Table *out=(T_Table*)malloc(sizeof(T_Table)); memset(out,0,sizeof(*out));
 out->array=(TValue*)calloc(n?n:1,sizeof(TValue)); setnilvalue(&out->array[0]);
 out->nasize=n;
 for(int i=0;i<n;i++) out->array[i]=ks[i];
 out->hash=(T_Node*)calloc(8,sizeof(T_Node)); out->nhsize=8; out->metatable=NULL;
 free(ks);
 top(L)=0; settabvalue(stack(L),out); top(L)=1; return 1;
}
/* values(t) -> {all values, in iteration order} */
static int t_values(lua_State *L){
 TValue tv=stack(L)[0]; int n0=top(L);
 int n=0; int cap=8;
 TValue *vs=(TValue*)malloc(sizeof(TValue)*cap); if(!vs){top(L)=0;setnilvalue(stack(L));top(L)=1;return 1;}
 if(tv.tag==LUA_TTABLE){
  T_Table *tb=tv.u.tab;
  for(int i=0;i<tb->nasize;i++) if(!isnil(&tb->array[i])){
    if(n>=cap){cap*=2;vs=(TValue*)realloc(vs,sizeof(TValue)*cap);}
    vs[n++]=tb->array[i];
  }
  for(int i=0;i<tb->nhsize;i++) if(tb->hash[i].key.tag!=LUA_TNIL && tb->hash[i].val.tag!=LUA_TNIL){
    if(n>=cap){cap*=2;vs=(TValue*)realloc(vs,sizeof(TValue)*cap);}
    vs[n++]=tb->hash[i].val;
  }
 }
 T_Table *out=(T_Table*)malloc(sizeof(T_Table)); memset(out,0,sizeof(*out));
 out->array=(TValue*)calloc(n?n:1,sizeof(TValue)); setnilvalue(&out->array[0]);
 out->nasize=n;
 for(int i=0;i<n;i++) out->array[i]=vs[i];
 out->hash=(T_Node*)calloc(8,sizeof(T_Node)); out->nhsize=8; out->metatable=NULL;
 free(vs);
 top(L)=0; settabvalue(stack(L),out); top(L)=1; return 1;
}
/* filter(t) -> {v for v in values(t) that are truthy}.
 * (Predicate-arg filter/map need a C->PFK call bridge which the VM does not
 * expose; these operate on truthiness only.) */
static int t_filter(lua_State *L){
 TValue tv=stack(L)[0];
 T_Table *out=(T_Table*)malloc(sizeof(T_Table)); memset(out,0,sizeof(*out));
 out->array=(TValue*)calloc(1,sizeof(TValue)); setnilvalue(&out->array[0]);
 out->nasize=0;
 out->hash=(T_Node*)calloc(8,sizeof(T_Node)); out->nhsize=8; out->metatable=NULL;
 int n=0;
 if(tv.tag==LUA_TTABLE){
  T_Table *tb=tv.u.tab;
  for(int i=0;i<tb->nasize;i++){
   if(isnil(&tb->array[i])||isfalse(&tb->array[i])) continue;
   int ns=1; while(ns<n+1)ns*=2;
   if(ns>out->nasize){
    out->array=(TValue*)realloc(out->array,sizeof(TValue)*ns);
    for(int k=out->nasize;k<ns;k++)setnilvalue(&out->array[k]);
    out->nasize=ns;
   }
   out->array[n++]=tb->array[i];
  }
 }
 top(L)=0; settabvalue(stack(L),out); top(L)=1; return 1;
}
/* map(t, keys) -> {t[keys[i]] for i} — look up an array of keys. */
static int t_map(lua_State *L){
 TValue tv=stack(L)[0], kv=stack(L)[1];
 T_Table *out=(T_Table*)malloc(sizeof(T_Table)); memset(out,0,sizeof(*out));
 out->array=(TValue*)calloc(1,sizeof(TValue)); setnilvalue(&out->array[0]);
 out->nasize=0;
 out->hash=(T_Node*)calloc(8,sizeof(T_Node)); out->nhsize=8; out->metatable=NULL;
 int n=0;
 if(tv.tag==LUA_TTABLE && kv.tag==LUA_TTABLE){
  T_Table *tb=tv.u.tab, *kt=kv.u.tab;
  for(int i=0;i<kt->nasize;i++){
   if(isnil(&kt->array[i])) continue;
   TValue outv;
   table_get(L,tb,&kt->array[i],&outv);
   int ns=1; while(ns<n+1)ns*=2;
   if(ns>out->nasize){
    out->array=(TValue*)realloc(out->array,sizeof(TValue)*ns);
    for(int k=out->nasize;k<ns;k++)setnilvalue(&out->array[k]);
    out->nasize=ns;
   }
   out->array[n++]=outv;
  }
 }
 top(L)=0; settabvalue(stack(L),out); top(L)=1; return 1;
}
/* table.find(t, v) -> 1-based index or nil */
static int t_find(lua_State *L){
 TValue tv=stack(L)[0], vv=stack(L)[1]; int n0=top(L); top(L)=0;
 if(n0>=2&&tv.tag==LUA_TTABLE){
  T_Table *tb=tv.u.tab;
  for(int i=0;i<tb->nasize;i++) if(!isnil(&tb->array[i])&&values_equal(&tb->array[i],&vv)){ setnvalue(stack(L),(lua_Number)(i+1)); top(L)=1; return 1; }
 }
 setnilvalue(stack(L)); top(L)=1; return 1;
}
/* table.sum(t) -> sum of numeric array elements */
static int t_sum(lua_State *L){
 TValue tv=stack(L)[0]; top(L)=0; double acc=0;
 if(tv.tag==LUA_TTABLE){ T_Table *tb=tv.u.tab; for(int i=0;i<tb->nasize;i++) if(tb->array[i].tag==LUA_TNUMBER) acc+=tb->array[i].u.n; }
 setnvalue(stack(L),acc); top(L)=1; return 1;
}
/* table.minmax(t) -> min, max of numeric array elements */
static int t_minmax(lua_State *L){
 TValue tv=stack(L)[0]; top(L)=0; double mn=0,mx=0; int seen=0;
 if(tv.tag==LUA_TTABLE){ T_Table *tb=tv.u.tab; for(int i=0;i<tb->nasize;i++) if(tb->array[i].tag==LUA_TNUMBER){ double v=tb->array[i].u.n; if(!seen){mn=mx=v;seen=1;} else { if(v<mn)mn=v; if(v>mx)mx=v; } } }
 setnvalue(stack(L),mn); setnvalue(stack(L)+1,mx); top(L)=2; return 2;
}
void luaopen_table(lua_State *L) {
  T_Table *lib = get_subtable(L, "table");
  set_cfunc_in_table(L, lib, "insert", t_insert);
  set_cfunc_in_table(L, lib, "remove", t_remove);
  set_cfunc_in_table(L, lib, "concat", t_concat);
  set_cfunc_in_table(L, lib, "sort", t_sort);
  set_cfunc_in_table(L, lib, "pack", t_pack);
  set_cfunc_in_table(L, lib, "has", t_has);
  set_cfunc_in_table(L, lib, "clear", t_clear);
  set_cfunc_in_table(L, lib, "keys", t_keys);
  set_cfunc_in_table(L, lib, "values", t_values);
  set_cfunc_in_table(L, lib, "filter", t_filter);
  set_cfunc_in_table(L, lib, "map", t_map);
  set_cfunc_in_table(L, lib, "find", t_find);
  set_cfunc_in_table(L, lib, "sum", t_sum);
  /* (removed bogus clamp_all alias) */
  set_cfunc_in_table(L, lib, "minmax", t_minmax);
}
