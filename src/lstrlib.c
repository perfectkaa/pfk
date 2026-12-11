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
  int nargs_in = top(L);
  top(L) = 0;
  if (s->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  int slen = (int)s->u.s->len;
  int si = (nargs_in >= 2 && i->tag == LUA_TNUMBER) ? (int)i->u.n : 1;
  int sj = (nargs_in >= 3 && j->tag == LUA_TNUMBER) ? (int)j->u.n : slen;
  /* BUGFIX: Lua negative indices count from the end (-1 = last char).
   * They were clamped to 1, so sub("hello", -3) returned "hello". */
  if (si < 0) si = slen + si + 1;
  if (sj < 0) sj = slen + sj + 1;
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
/* byte(s [, i [, j]]) — BUGFIX: wrote EVERY byte of s into the stack
 * (overwriting s itself mid-loop -> segfault, and unbounded writes past
 * the stack for long strings); i/j were ignored.  Lua default: i=1, j=i. */
static int s_byte(lua_State *L) {
  int nargs = top(L);
  TValue sv = stack(L)[0];
  TValue iv = stack(L)[1], jv = stack(L)[2];
  top(L) = 0;
  if (nargs < 1 || sv.tag != LUA_TSTRING) return 0;
  T_String *str = sv.u.s;
  int slen = (int)str->len;
  int i = (nargs >= 2 && iv.tag == LUA_TNUMBER) ? (int)iv.u.n : 1;
  int j = (nargs >= 3 && jv.tag == LUA_TNUMBER) ? (int)jv.u.n : i;
  if (i < 0) i = slen + i + 1;
  if (j < 0) j = slen + j + 1;
  if (i < 1) i = 1;
  if (j > slen) j = slen;
  if (i > j) return 0;
  int n = j - i + 1;
  if (n > 4096) n = 4096;
  if (L->thread.stacksize < n + 1) {
    TValue *ns = (TValue *)realloc(L->thread.stack, sizeof(TValue) * (size_t)(n + 1));
    if (!ns) return 0;
    for (int k = L->thread.stacksize; k < n + 1; k++) setnilvalue(&ns[k]);
    L->thread.stack = ns;
    L->thread.stacksize = n + 1;
  }
  for (int k = 0; k < n; k++)
    setnvalue(stack(L) + k, (lua_Number)(unsigned char)str->data[i - 1 + k]);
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
  double dc = n->u.n;
  int cnt = (dc > 0 && dc < 2147483647.0) ? (int)dc : 0;
  /* BUGFIX: slen*cnt overflowed int (huge rep => negative malloc / heap
   * overflow). Cap the result at 64 MB and fail soft with "". */
  if (slen > 0 && (long long)slen * cnt > (64LL << 20)) cnt = 0;
  int total = slen * cnt;
  char *buf = (char *)malloc((size_t)total + 1);
  if (!buf) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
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

/* format(fmt, ...) — supports %d %i %u %x %X %o %s %f %g %e %c %%
 * BUGFIX: the old code zeroed top(L) first, so every argument read as
 * empty/0; precision forms like %.2f were not parsed either. */
static int s_format(lua_State *L) {
  int narg_in = top(L);
  TValue fmtv = L->thread.stack[0];
  if (fmtv.tag != LUA_TSTRING) {
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  TValue args[32];
  int na = narg_in - 1; if (na > 32) na = 32; if (na < 0) na = 0;
  for (int i = 0; i < na; i++) args[i] = L->thread.stack[1 + i];
  const char *src = fmtv.u.s->data;
  size_t cap = strlen(src) + 256, len = 0;
  char *buf = (char *)malloc(cap);
  int argi = 0;
  while (*src) {
    if (*src != '%') { buf[len++] = *src++; }
    else if (src[1] == '%') { buf[len++] = '%'; src += 2; argi++; }
    else {
      /* scan a minimal spec: % [flags] [width] [.prec] conv */
      char spec[24];
      int si = 0;
      spec[si++] = '%';
      const char *p = src + 1;
      while (*p && strchr("-+ #0", *p) && si < 22) spec[si++] = *p++;
      while (*p >= '0' && *p <= '9' && si < 22) spec[si++] = *p++;
      if (*p == '.') { spec[si++] = *p++; while (*p >= '0' && *p <= '9' && si < 22) spec[si++] = *p++; }
      char conv = *p ? *p : '%';
      /* integer conversions receive (unsigned) long long: add "ll" */
      if (strchr("diuxXo", conv) && si < 21) { spec[si++] = 'l'; spec[si++] = 'l'; }
      spec[si++] = conv;
      spec[si] = 0;
      TValue *a = (argi < na) ? &args[argi] : NULL;
      argi++;
      char tmp[1024];
      int n = -1;
      switch (conv) {
        case 'd': case 'i':
          n = snprintf(tmp, sizeof(tmp), spec, a ? (long long)a->u.n : 0);
          break;
        case 'u': case 'x': case 'X': case 'o':
          n = snprintf(tmp, sizeof(tmp), spec, a ? (unsigned long long)a->u.n : 0);
          break;
        case 'f': case 'g': case 'e': case 'G': case 'E':
          n = snprintf(tmp, sizeof(tmp), spec, a ? a->u.n : 0.0);
          break;
        case 'c':
          n = snprintf(tmp, sizeof(tmp), spec, a ? (int)a->u.n : 0);
          break;
        case 's': {
          const char *sv = "";
          T_String *ts = NULL;
          if (a && a->tag == LUA_TSTRING) { sv = a->u.s->data; ts = a->u.s; }
          if (!strchr(spec, '.') && ts) {
            size_t sl = ts->len;
            if (len + sl + 1 > cap) { cap = len + sl + 256; buf = (char *)realloc(buf, cap); }
            memcpy(buf + len, sv, sl); len += sl;
            src = p + 1;
            continue;
          }
          n = snprintf(tmp, sizeof(tmp), spec, sv);
          break;
        }
        default:
          n = snprintf(tmp, sizeof(tmp), "%%%c", conv);
          break;
      }
      if (n > 0) {
        size_t need = (size_t)n;
        if (len + need + 1 > cap) { cap = (len + need + 1) * 2; buf = (char *)realloc(buf, cap); }
        memcpy(buf + len, tmp, need); len += need;
      }
      src = p + 1;
    }
    if (len + 2 > cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
  }
  buf[len] = 0;
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)len));
  free(buf);
  top(L) = 1;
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

/* BRRR: extra string builtins */
static int s_reverse(lua_State *L){
 TValue v=stack(L)[0]; int n0=top(L); top(L)=0;
 if(n0<1||v.tag!=LUA_TSTRING){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
 const char *d=v.u.s->data; int n=(int)v.u.s->len;
 char *b=malloc(n?n:1); if(!b){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
 for(int i=0;i<n;i++)b[i]=d[n-1-i]; b[n]=0;
 setstrvalue(stack(L),intern_string(L,b,(unsigned int)n)); free(b); top(L)=1; return 1;
}
static int s_trim(lua_State *L){
 TValue v=stack(L)[0]; int n0=top(L); top(L)=0;
 if(n0<1||v.tag!=LUA_TSTRING){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
 const char *d=v.u.s->data; int n=(int)v.u.s->len,i=0,j=n-1;
 while(i<=j&&isspace((unsigned char)d[i]))i++;
 while(j>=i&&isspace((unsigned char)d[j]))j--;
 if(i>j){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
 char *b=malloc(j-i+2); if(!b){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
 memcpy(b,d+i,j-i+1); b[j-i+1]=0;
 setstrvalue(stack(L),intern_string(L,b,(unsigned int)(j-i+1))); free(b); top(L)=1; return 1;
}
static int s_startswith(lua_State *L){
 TValue a=stack(L)[0],b=stack(L)[1]; int n0=top(L); top(L)=0; int ok=0;
 if(n0>=2&&a.tag==LUA_TSTRING&&b.tag==LUA_TSTRING&&a.u.s->len>=b.u.s->len)
  ok=memcmp(a.u.s->data,b.u.s->data,b.u.s->len)==0;
 setbvalue(stack(L),ok); top(L)=1; return 1;
}
static int s_endswith(lua_State *L){
 TValue a=stack(L)[0],b=stack(L)[1]; int n0=top(L); top(L)=0; int ok=0;
 if(n0>=2&&a.tag==LUA_TSTRING&&b.tag==LUA_TSTRING&&a.u.s->len>=b.u.s->len)
  ok=memcmp(a.u.s->data+a.u.s->len-b.u.s->len,b.u.s->data,b.u.s->len)==0;
 setbvalue(stack(L),ok); top(L)=1; return 1;
}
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
  set_cfunc_in_table(L, lib, "reverse", s_reverse);
  set_cfunc_in_table(L, lib, "trim", s_trim);
  set_cfunc_in_table(L, lib, "startswith", s_startswith);
  set_cfunc_in_table(L, lib, "endswith", s_endswith);
}
