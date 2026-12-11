/* lutf8lib.c — utf8 standard library.
 *
 *  Provides: len, offset, codepoint.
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
    t->hash = (T_Node *)calloc(4, sizeof(T_Node));
    t->nhsize = 4;
    t->metatable = NULL;
    settabvalue(&val, t);
    table_set(L, L->gtable, &key, &val);
    return t;
  }
  return val.u.tab;
}

/* len(s) - count UTF-8 codepoints */
static int u_len(lua_State *L) {
  StkId s = stack(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setnvalue(stack(L), 0);
    return 1;
  }
  const char *data = s->u.s->data;
  int len = (int)s->u.s->len;
  int count = 0;
  int i = 0;
  while (i < len) {
    unsigned char c = data[i];
    if (c < 0x80) i += 1;
    else if (c < 0xC0) { i++; break; } /* invalid */
    else if (c < 0xE0) i += 2;
    else if (c < 0xF0) i += 3;
    else i += 4;
    count++;
  }
  setnvalue(stack(L), count);
  top(L) = 1;
  return 1;
}

/* offset(s, n [, pos]) */
static int u_offset(lua_State *L) {
  StkId s = stack(L);
  StkId n = stack(L) + 1;
  top(L) = 0;
  if (s->tag != LUA_TSTRING || n->tag != LUA_TNUMBER) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "bad arguments", 13));
    top(L) = 2;
    return 2;
  }
  int cnt = (int)n->u.n;
  const char *data = s->u.s->data;
  int slen = (int)s->u.s->len;
  int i = 0;
  int count = 0;
  while (i < slen) {
    unsigned char c = data[i];
    int adv;
    if (c < 0x80) adv = 1;
    else if (c < 0xE0) adv = 2;
    else if (c < 0xF0) adv = 3;
    else adv = 4;
    i += adv;
    count++;
    if (count == cnt) {
      setnvalue(stack(L), i);
      top(L) = 1;
      return 1;
    }
  }
  setnilvalue(stack(L));
  top(L) = 1;
  return 1;
}

/* codepoint(s [, pos]) */
static int u_codepoint(lua_State *L) {
  StkId s = stack(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setnilvalue(stack(L));
    setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
    top(L) = 2;
    return 2;
  }
  const char *data = s->u.s->data;
  int len = (int)s->u.s->len;
  int i = 0;
  unsigned char c = data[0];
  if (c < 0x80) {
    setnvalue(stack(L), c);
  } else if (c < 0xE0) {
    if (i + 1 < len) {
      unsigned cp = ((c & 0x1F) << 6) | (data[1] & 0x3F);
      setnvalue(stack(L), cp);
    } else setnilvalue(stack(L));
  } else if (c < 0xF0) {
    if (i + 2 < len) {
      unsigned cp = ((c & 0x0F) << 12) | ((data[1] & 0x3F) << 6) | (data[2] & 0x3F);
      setnvalue(stack(L), cp);
    } else setnilvalue(stack(L));
  } else {
    if (i + 3 < len) {
      unsigned cp = ((c & 0x07) << 18) | ((data[1] & 0x3F) << 12) |
                    ((data[2] & 0x3F) << 6) | (data[3] & 0x3F);
      setnvalue(stack(L), cp);
    } else setnilvalue(stack(L));
  }
  top(L) = 1;
  return 1;
}


static int utf8_char_fn(lua_State *L){
 double cp=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;
 char buf[5]; int n=0;
 unsigned long code=(unsigned long)cp;
 if(code<0x80){buf[n++]=(char)code;}
 else if(code<0x800){buf[n++]= (char)(0xC0|(code>>6)); buf[n++]= (char)(0x80|(code&0x3F));}
 else if(code<0x10000){buf[n++]= (char)(0xE0|(code>>12)); buf[n++]= (char)(0x80|((code>>6)&0x3F)); buf[n++]= (char)(0x80|(code&0x3F));}
 else {buf[n++]= (char)(0xF0|(code>>18)); buf[n++]= (char)(0x80|((code>>12)&0x3F)); buf[n++]= (char)(0x80|((code>>6)&0x3F)); buf[n++]= (char)(0x80|(code&0x3F));}
 buf[n]=0;
 top(L)=0; setstrvalue(stack(L),intern_string(L,buf,n)); top(L)=1; return 1;
}
void luaopen_utf8(lua_State *L) {
  T_Table *lib = get_subtable(L, "utf8");
  set_cfunc_in_table(L, lib, "len", u_len);
  set_cfunc_in_table(L, lib, "offset", u_offset);
  set_cfunc_in_table(L, lib, "codepoint", u_codepoint);
  set_cfunc_in_table(L, lib, "char", utf8_char_fn);
}
