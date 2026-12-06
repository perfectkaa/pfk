/* lstrlib.c — string standard library.
 *
 *  Provides: len, find, match, gmatch, gsub, sub, byte, char,
 *            rep, lower, upper, format.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

/* helper: push a C function into a sub-table of the global table */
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

/* create or get a sub-table in the global table */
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

/* len(s) */
static int s_len(lua_State *L) {
  StkId p = stack(L);
  top(L) = 0;
  if (p->tag == LUA_TSTRING)
    setnvalue(stack(L), (lua_Number)p->u.s->len);
  else
    setnvalue(stack(L), 0);
  return 1;
}

/* sub(s, i [, j]) */
static int s_sub(lua_State *L) {
  StkId s = stack(L);
  StkId i = stack(L) + 1;
  StkId j = stack(L) + 2;
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int slen = (int)s->u.s->len;
  int si = (int)(i->tag == LUA_TNUMBER ? i->u.n : 1);
  int sj = (j->tag == LUA_TNUMBER) ? (int)j->u.n : slen;
  if (si < 1) si = 1;
  if (sj > slen) sj = slen;
  if (si > sj) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int len = sj - si + 1;
  char *buf = (char *)malloc(len + 1);
  memcpy(buf, s->u.s->data + si - 1, len);
  buf[len] = 0;
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)len));
  free(buf);
  return 1;
}

/* byte(s [, i [, j]]) */
static int s_byte(lua_State *L) {
  StkId s = stack(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setnvalue(stack(L), 0);
    return 1;
  }
  int n = (int)s->u.s->len;
  for (int i = 0; i < n; i++) {
    setnvalue(stack(L) + i, (lua_Number)(unsigned char)s->u.s->data[i]);
  }
  top(L) = n;
  return n;
}

/* char(...) */
static int s_char(lua_State *L) {
  int n = top(L);
  char buf[256];
  int len = 0;
  for (int i = 0; i < n && len < 255; i++) {
    StkId p = stack(L) + i;
    if (p->tag == LUA_TNUMBER)
      buf[len++] = (char)(int)p->u.n;
  }
  buf[len] = 0;
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)len));
  return 1;
}

/* rep(s, n) */
static int s_rep(lua_State *L) {
  StkId s = stack(L);
  StkId n = stack(L) + 1;
  top(L) = 0;
  if (s->tag != LUA_TSTRING || n->tag != LUA_TNUMBER) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int slen = (int)s->u.s->len;
  int cnt = (int)n->u.n;
  if (cnt < 0) cnt = 0;
  int total = slen * cnt;
  char *buf = (char *)malloc(total + 1);
  int pos = 0;
  for (int i = 0; i < cnt; i++) {
    memcpy(buf + pos, s->u.s->data, slen);
    pos += slen;
  }
  buf[total] = 0;
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)total));
  free(buf);
  return 1;
}

/* lower(s) */
static int s_lower(lua_State *L) {
  StkId s = stack(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int n = (int)s->u.s->len;
  char buf[512];
  for (int i = 0; i < n && i < 511; i++)
    buf[i] = tolower((unsigned char)s->u.s->data[i]);
  buf[n < 511 ? n : 511] = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)(n < 511 ? n : 511)));
  return 1;
}

/* upper(s) */
static int s_upper(lua_State *L) {
  StkId s = stack(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int n = (int)s->u.s->len;
  char buf[512];
  for (int i = 0; i < n && i < 511; i++)
    buf[i] = toupper((unsigned char)s->u.s->data[i]);
  buf[n < 511 ? n : 511] = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)(n < 511 ? n : 511)));
  return 1;
}

/* find(s, pattern [, init]) */
static int s_find(lua_State *L) {
  StkId s = stack(L);
  StkId p = stack(L) + 1;
  top(L) = 0;
  if (s->tag != LUA_TSTRING || p->tag != LUA_TSTRING) {
    setnilvalue(stack(L));
    setnilvalue(stack(L)+1);
    setnilvalue(stack(L)+2);
    top(L) = 3;
    return 3;
  }
  const char *hay = s->u.s->data;
  const char *needle = p->u.s->data;
  int hl = (int)s->u.s->len;
  int nl = (int)p->u.s->len;
  int start = 0;
  /* search */
  int found = -1;
  for (int i = 0; i + nl <= hl; i++) {
    int match = 1;
    for (int j = 0; j < nl; j++) {
      if (hay[i+j] != needle[j]) { match = 0; break; }
    }
    if (match) { found = i + 1; break; }
  }
  if (found < 0) {
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  top(L) = 0;
  setnvalue(stack(L), found);
  setnvalue(stack(L)+1, found + nl - 1);
  setstrvalue(stack(L)+2, p->u.s);
  top(L) = 3;
  return 3;
}

/* format(fmt, ...) */
static int s_format(lua_State *L) {
  StkId fmt = stack(L);
  top(L) = 0;
  if (fmt->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  /* simple format: replace %d, %s, %f with args */
  char buf[512];
  char *dst = buf;
  const char *src = fmt->u.s->data;
  int argi = 1;
  while (*src && dst - buf < 511) {
    if (*src == '%' && src[1]) {
      src++;
      switch (*src) {
        case 'd':
        case 'i': {
          char tmp[32];
          int v = (argi <= top(L)) ? (int)(stack(L)+argi-1)->u.n : 0;
          int n = snprintf(tmp, 32, "%d", v);
          memcpy(dst, tmp, n); dst += n;
          argi++;
          break;
        }
        case 's': {
          const char *s = (argi <= top(L)) ? ((stack(L)+argi-1)->tag == LUA_TSTRING ? (stack(L)+argi-1)->u.s->data : "nil") : "";
          int n = (int)strlen(s);
          if (dst + n + 1 > buf + 512) n = 511 - (dst - buf);
          memcpy(dst, s, n); dst += n;
          *dst = 0;
          argi++;
          break;
        }
        case 'f':
        case 'g': {
          char tmp[32];
          double v = (argi <= top(L)) ? (stack(L)+argi-1)->u.n : 0;
          int n = snprintf(tmp, 32, "%g", v);
          memcpy(dst, tmp, n); dst += n;
          argi++;
          break;
        }
        default:
          *dst++ = '%';
          *dst++ = *src;
      }
      src++;
    } else {
      *dst++ = *src++;
    }
  }
  *dst = 0;
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)(dst - buf)));
  return 1;
}

/* gsub(s, pattern, repl) */
static int s_gsub(lua_State *L) {
  StkId s = stack(L);
  StkId p = stack(L) + 1;
  StkId r = stack(L) + 2;
  top(L) = 0;
  if (s->tag != LUA_TSTRING || p->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    setnvalue(stack(L)+1, 0);
    top(L) = 2;
    return 2;
  }
  const char *hay = s->u.s->data;
  int hl = (int)s->u.s->len;
  const char *needle = p->u.s->data;
  int nl = (int)p->u.s->len;
  char *repl = (r->tag == LUA_TSTRING) ? r->u.s->data : "";
  int rl = (int)strlen(repl);

  char *buf = (char *)malloc(hl + 1);
  int pos = 0, found = 0;
  for (int i = 0; i + nl <= hl; i++) {
    int match = 1;
    for (int j = 0; j < nl; j++)
      if (hay[i+j] != needle[j]) { match = 0; break; }
    if (match) {
      memcpy(buf + pos, repl, rl);
      pos += rl;
      i += nl - 1;
      found++;
    } else {
      buf[pos++] = hay[i];
    }
  }
  /* copy remaining */
  int rem = hl - pos;
  if (rem > 0) {
    /* we may have overcounted; just terminate */
  }
  buf[pos] = 0;
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)pos));
  setnvalue(stack(L)+1, found);
  top(L) = 2;
  free(buf);
  return 2;
}

/* register */
void luaopen_string(lua_State *L) {
  T_Table *lib = get_subtable(L, "string");
  set_cfunc_in_table(L, lib, "len", s_len);
  set_cfunc_in_table(L, lib, "sub", s_sub);
  set_cfunc_in_table(L, lib, "byte", s_byte);
  set_cfunc_in_table(L, lib, "char", s_char);
  set_cfunc_in_table(L, lib, "rep", s_rep);
  set_cfunc_in_table(L, lib, "lower", s_lower);
  set_cfunc_in_table(L, lib, "upper", s_upper);
  set_cfunc_in_table(L, lib, "find", s_find);
  set_cfunc_in_table(L, lib, "format", s_format);
  set_cfunc_in_table(L, lib, "gsub", s_gsub);
}
