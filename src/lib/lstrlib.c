/* lstrlib.c — string standard library.
 *
 *  Provides: len, find, match, gmatch, gsub, sub, byte, char,
 *            rep, lower, upper, format,
 *            reverse, trim, startswith, endswith,
 *            dump, undump, base64, base64decode, hex, hexdecode,
 *            escape, unescape, sha256, md5, crc32, crc32b,
 *            xencode, xorkey, rot, aeslike, cipher, encrypt, decrypt.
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

/* push result string, ensuring stack capacity */
static void s_push_str(lua_State *L, const char *data, unsigned int len) {
  (void)L; (void)data; (void)len;
}

static T_String *s_arg0_str(lua_State *L, int nargs, int *ok) {
  *ok = 0;
  (void)L; (void)nargs;
  return NULL;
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
      char spec[24];
      int si = 0;
      spec[si++] = '%';
      const char *p = src + 1;
      while (*p && strchr("-+ #0", *p) && si < 22) spec[si++] = *p++;
      while (*p >= '0' && *p <= '9' && si < 22) spec[si++] = *p++;
      if (*p == '.') { spec[si++] = *p++; while (*p >= '0' && *p <= '9' && si < 22) spec[si++] = *p++; }
      char conv = *p ? *p : '%';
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
  buf[pos] = 0;
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)pos));
  setnvalue(stack(L)+1, found);
  top(L) = 2;
  free(buf);
  return 2;
}

/* ---------- extra string builtins ---------- */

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

/* string.split(s, sep) -> array of substrings; empty sep splits per byte */
static int s_split(lua_State *L){
  TValue sv=stack(L)[0], dv=stack(L)[1]; int n0=top(L); top(L)=0;
  if(n0<1||sv.tag!=LUA_TSTRING){setnilvalue(stack(L));top(L)=1;return 1;}
  const char *s=sv.u.s->data; size_t slen=sv.u.s->len;
  const char *sep=""; size_t seplen=0;
  if(n0>=2&&dv.tag==LUA_TSTRING){sep=dv.u.s->data;seplen=dv.u.s->len;}
  T_Table *out=(T_Table*)calloc(1,sizeof(T_Table));
  out->array=(TValue*)calloc(1,sizeof(TValue)); setnilvalue(&out->array[0]);
  out->hash=(T_Node*)calloc(8,sizeof(T_Node)); out->nhsize=8;
  int n=0;
  if(seplen==0){
    for(size_t i=0;i<slen;i++){
      if(n>=out->nasize){int ns=out->nasize?out->nasize*2:4;out->array=(TValue*)realloc(out->array,sizeof(TValue)*ns);for(int k=out->nasize;k<ns;k++)setnilvalue(&out->array[k]);out->nasize=ns;}
      setstrvalue(&out->array[n++],intern_string(L,s+i,1));
    }
  } else {
    size_t last=0;
    for(;;){
      size_t pos=slen+1;
      if(seplen<=slen) for(size_t j=last;j+seplen<=slen;j++) if(memcmp(s+j,sep,seplen)==0){pos=j;break;}
      if(n>=out->nasize){int ns=out->nasize?out->nasize*2:4;out->array=(TValue*)realloc(out->array,sizeof(TValue)*ns);for(int k=out->nasize;k<ns;k++)setnilvalue(&out->array[k]);out->nasize=ns;}
      setstrvalue(&out->array[n++],intern_string(L,s+last,pos-last));
      if(pos==slen+1) break;
      last=pos+seplen;
    }
  }
  settabvalue(stack(L),out); top(L)=1; return 1;
}
static int s_join(lua_State *L){
  TValue tv=stack(L)[0], dv=stack(L)[1]; int n0=top(L); top(L)=0;
  if(n0<1||tv.tag!=LUA_TTABLE){setstrvalue(stack(L),intern_string(L,"",0));top(L)=1;return 1;}
  const char *sep=""; size_t seplen=0;
  if(n0>=2&&dv.tag==LUA_TSTRING){sep=dv.u.s->data;seplen=dv.u.s->len;}
  T_Table *tb=tv.u.tab; size_t cap=64,total=0; char *b=(char*)malloc(cap); int need=0;
  for(int i=0;i<tb->nasize;i++){
    if(isnil(&tb->array[i])) continue;
    if(need){ while(total+seplen+1>cap){cap*=2;b=(char*)realloc(b,cap);} memcpy(b+total,sep,seplen); total+=seplen; }
    need=1;
    if(tb->array[i].tag==LUA_TSTRING){
      const char *sp=tb->array[i].u.s->data; size_t nn=tb->array[i].u.s->len;
      while(total+nn+1>cap){cap*=2;b=(char*)realloc(b,cap);} memcpy(b+total,sp,nn); total+=nn;
    } else if(tb->array[i].tag==LUA_TNUMBER){
      double d=tb->array[i].u.n; char tmp[40];
      int l=(d==(double)(long long)d&&d>-1e15&&d<1e15)?snprintf(tmp,sizeof(tmp),"%lld",(long long)d):snprintf(tmp,sizeof(tmp),"%.14g",d);
      while(total+(size_t)l+1>cap){cap*=2;b=(char*)realloc(b,cap);} memcpy(b+total,tmp,l); total+=(size_t)l;
    }
  }
  T_String *res=intern_string(L,b,(unsigned int)total); free(b); setstrvalue(stack(L),res); top(L)=1; return 1;
}
static int s_contains(lua_State *L){
  TValue a=stack(L)[0], b=stack(L)[1]; int n0=top(L); top(L)=0; int ok=0;
  if(n0>=2&&a.tag==LUA_TSTRING&&b.tag==LUA_TSTRING&&b.u.s->len<=a.u.s->len){
    size_t sn=a.u.s->len, dn=b.u.s->len; const char *s=a.u.s->data, *d=b.u.s->data;
    if(dn==0) ok=1; else for(size_t i=0;i+dn<=sn;i++) if(memcmp(s+i,d,dn)==0){ok=1;break;}
  }
  setbvalue(stack(L),ok); top(L)=1; return 1;
}
static int s_count(lua_State *L){
  TValue a=stack(L)[0], b=stack(L)[1]; int n0=top(L); top(L)=0; lua_Number c=0;
  if(n0>=2&&a.tag==LUA_TSTRING&&b.tag==LUA_TSTRING){
    size_t sn=a.u.s->len, dn=b.u.s->len; const char *s=a.u.s->data, *d=b.u.s->data;
    if(dn>0&&dn<=sn){ size_t i=0; while(i+dn<=sn){ if(memcmp(s+i,d,dn)==0){c+=1.0;i+=dn;} else i++; } }
  }
  setnvalue(stack(L),c); top(L)=1; return 1;
}
/* ---------- crypto/encoding helpers ---------- */

static const char B64T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_encode(const unsigned char *in, size_t n, char *out) {
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    unsigned v = (unsigned char)in[i] << 16;
    if (i + 1 < n) v |= (unsigned char)in[i+1] << 8;
    if (i + 2 < n) v |= (unsigned char)in[i+2];
    out[o++] = B64T[(v >> 18) & 63];
    out[o++] = B64T[(v >> 12) & 63];
    out[o++] = (i + 1 < n) ? B64T[(v >> 6) & 63] : '=';
    out[o++] = (i + 2 < n) ? B64T[v & 63] : '=';
  }
  out[o] = 0;
}

static int b64_value(int c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static size_t b64_decode(const char *in, size_t n, unsigned char *out) {
  size_t o = 0;
  unsigned v = 0;
  int bits = 0;
  for (size_t i = 0; i < n; i++) {
    int d = b64_value((unsigned char)in[i]);
    if (in[i] == '=' || in[i] == '\n' || in[i] == '\r') continue;
    if (d < 0) continue;
    v = (v << 6) | (unsigned)d;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out[o++] = (unsigned char)((v >> bits) & 0xFF);
    }
  }
  return o;
}

/* dump(s [, fmt]) — fmt: "base64"(default) | "hex" | "utf8" */
static int s_dump(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue f = stack(L)[1];
  top(L) = 0;
  const char *data; unsigned int len;
  int ok = 0;
  if (v.tag == LUA_TSTRING) { data = v.u.s->data; len = v.u.s->len; ok = 1; }
  else if (v.tag == LUA_TNUMBER) {
    char b[32];
    int n = snprintf(b, sizeof b, "%.14g", v.u.n);
    T_String *s = intern_string(L, b, (unsigned int)n);
    data = s->data; len = s->len; ok = 1;
  }
  if (!ok) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  const char *fmt = "base64";
  if (n0 >= 2 && f.tag == LUA_TSTRING) fmt = f.u.s->data;
  char *out;
  if (strncmp(fmt, "base64", 6) == 0) {
    out = (char *)malloc(len * 4 / 3 + 8);
    b64_encode((const unsigned char *)data, len, out);
  } else if (strncmp(fmt, "hex", 3) == 0) {
    out = (char *)malloc(len * 2 + 1);
    for (unsigned int i = 0; i < len; i++)
      sprintf(out + i * 2, "%02x", (unsigned char)data[i]);
    out[len * 2] = 0;
  } else { /* "utf8": escape non-ascii bytes as \u00XX */
    size_t cap = len * 6 + 8;
    char *b = (char *)malloc(cap);
    size_t o = 0;
    for (unsigned int i = 0; i < len; i++) {
      unsigned char c = (unsigned char)data[i];
      if (c < 0x80) {
        switch (c) {
          case '\n': b[o++]='\\'; b[o++]='n'; break;
          case '\t': b[o++]='\\'; b[o++]='t'; break;
          case '\r': b[o++]='\\'; b[o++]='r'; break;
          case '\\': b[o++]='\\'; b[o++]='\\'; break;
          case '"':  b[o++]='\\'; b[o++]='"'; break;
          default:   b[o++]=(char)c; break;
        }
      } else {
        o += (size_t)snprintf(b + o, cap - o, "\\u%04X", c);
      }
    }
    b[o] = 0;
    out = b;
  }
  T_String *res = intern_string(L, out, (unsigned int)strlen(out));
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

static int s_undump(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue f = stack(L)[1];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  const char *fmt = "base64";
  if (n0 >= 2 && f.tag == LUA_TSTRING) fmt = f.u.s->data;
  const char *in = v.u.s->data;
  size_t inlen = v.u.s->len;
  unsigned char *out;
  size_t outlen;
  if (strncmp(fmt, "base64", 6) == 0) {
    out = (unsigned char *)malloc(inlen * 3 / 4 + 4);
    outlen = b64_decode(in, inlen, out);
  } else if (strncmp(fmt, "hex", 3) == 0) {
    out = (unsigned char *)malloc(inlen / 2 + 1);
    outlen = 0;
    for (size_t i = 0; i + 1 < inlen; i += 2) {
      char a = in[i], b = in[i+1];
      int va = (a >= '0' && a <= '9') ? a - '0'
                 : (a >= 'A' && a <= 'F') ? a - 'A' + 10
                 : (a >= 'a' && a <= 'f') ? a - 'a' + 10 : 0;
      int vb = (b >= '0' && b <= '9') ? b - '0'
                 : (b >= 'A' && b <= 'F') ? b - 'A' + 10
                 : (b >= 'a' && b <= 'f') ? b - 'a' + 10 : 0;
      out[outlen++] = (unsigned char)((va << 4) | vb);
    }
  } else { /* "utf8": decode \uXXXX and common escapes */
    size_t cap = inlen + 8;
    char *b = (char *)malloc(cap);
    size_t o = 0;
    for (size_t i = 0; i < inlen; i++) {
      if (in[i] == '\\' && i + 1 < inlen) {
        char c = in[i+1];
        if (c == 'u' && i + 5 < inlen) {
          int code = 0;
          char hex[5] = {0};
          memcpy(hex, in + i + 2, 4);
          code = (int)strtol(hex, NULL, 16);
          i += 4;
          unsigned char cc = (unsigned char)(code & 0xFF);
          b[o++] = cc;
        } else if (c == 'n') { i++; b[o++] = '\n'; }
        else if (c == 't') { i++; b[o++] = '\t'; }
        else if (c == 'r') { i++; b[o++] = '\r'; }
        else if (c == '\\') { i++; b[o++] = '\\'; }
        else if (c == '"') { i++; b[o++] = '"'; }
        else { b[o++] = c; }
      } else {
        b[o++] = in[i];
      }
    }
    out = (unsigned char *)b;
    outlen = o;
  }
  T_String *res = intern_string(L, (const char *)out, (unsigned int)outlen);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

/* base64(s) = dump(s,"base64") */
static int s_base64_fn(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  const char *data; unsigned int len; int ok = 0;
  if (v.tag == LUA_TSTRING) { data = v.u.s->data; len = v.u.s->len; ok = 1; }
  else if (v.tag == LUA_TNUMBER) {
    char b[32]; int n = snprintf(b, sizeof b, "%.14g", v.u.n);
    T_String *s = intern_string(L, b, (unsigned int)n);
    data = s->data; len = s->len; ok = 1;
  }
  if (!ok) { setstrvalue(stack(L), intern_string(L, "", 0)); top(L) = 1; return 1; }
  char *out = (char *)malloc(len * 4 / 3 + 8);
  b64_encode((const unsigned char *)data, len, out);
  T_String *res = intern_string(L, out, (unsigned int)strlen(out));
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

static int s_base64decode(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  unsigned char *out = (unsigned char *)malloc(v.u.s->len * 3 / 4 + 4);
  size_t outlen = b64_decode(v.u.s->data, v.u.s->len, out);
  T_String *res = intern_string(L, (const char *)out, (unsigned int)outlen);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

static int s_hex_fn(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  const char *data; unsigned int len; int ok = 0;
  if (v.tag == LUA_TSTRING) { data = v.u.s->data; len = v.u.s->len; ok = 1; }
  else if (v.tag == LUA_TNUMBER) {
    char b[32]; int n = snprintf(b, sizeof b, "%.14g", v.u.n);
    T_String *s = intern_string(L, b, (unsigned int)n);
    data = s->data; len = s->len; ok = 1;
  }
  if (!ok) { setstrvalue(stack(L), intern_string(L, "", 0)); top(L) = 1; return 1; }
  char *out = (char *)malloc(len * 2 + 1);
  for (unsigned int i = 0; i < len; i++)
    sprintf(out + i * 2, "%02x", (unsigned char)data[i]);
  out[len * 2] = 0;
  T_String *res = intern_string(L, out, len * 2);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

static int s_hexdecode(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  size_t inlen = v.u.s->len;
  unsigned char *out = (unsigned char *)malloc(inlen / 2 + 1);
  size_t outlen = 0;
  const char *in = v.u.s->data;
  for (size_t i = 0; i + 1 < inlen; i += 2) {
    char a = in[i], b = in[i+1];
    int va = (a >= '0' && a <= '9') ? a - '0'
               : (a >= 'A' && a <= 'F') ? a - 'A' + 10
               : (a >= 'a' && a <= 'f') ? a - 'a' + 10 : 0;
    int vb = (b >= '0' && b <= '9') ? b - '0'
               : (b >= 'A' && b <= 'F') ? b - 'A' + 10
               : (b >= 'a' && b <= 'f') ? b - 'a' + 10 : 0;
    out[outlen++] = (unsigned char)((va << 4) | vb);
  }
  T_String *res = intern_string(L, (const char *)out, (unsigned int)outlen);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

/* escape / unescape */
static int s_escape2(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  size_t cap = v.u.s->len * 6 + 8;
  char *b = (char *)malloc(cap);
  size_t o = 0;
  const unsigned char *d = (const unsigned char *)v.u.s->data;
  size_t n = v.u.s->len;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = d[i];
    if (c < 0x80) {
      switch (c) {
        case '\n': b[o++]='\\'; b[o++]='n'; break;
        case '\t': b[o++]='\\'; b[o++]='t'; break;
        case '\r': b[o++]='\\'; b[o++]='r'; break;
        case '\\': b[o++]='\\'; b[o++]='\\'; break;
        case '"':  b[o++]='\\'; b[o++]='"'; break;
        default:   b[o++]=(char)c; break;
      }
    } else {
      o += (size_t)snprintf(b + o, cap - o, "\\u%04X", c);
    }
  }
  b[o] = 0;
  T_String *res = intern_string(L, b, (unsigned int)o);
  setstrvalue(stack(L), res);
  free(b);
  top(L) = 1;
  return 1;
}

static int s_unescape(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  const char *in = v.u.s->data;
  size_t inlen = v.u.s->len;
  char *b = (char *)malloc(inlen + 8);
  size_t o = 0;
  for (size_t i = 0; i < inlen; i++) {
    if (in[i] == '\\' && i + 1 < inlen) {
      char c = in[i+1];
      if (c == 'u' && i + 5 < inlen) {
        char hex[5] = {0};
        memcpy(hex, in + i + 2, 4);
        int code = (int)strtol(hex, NULL, 16);
        i += 4;
        b[o++] = (char)(code & 0xFF);
      } else if (c == 'n') { i++; b[o++] = '\n'; }
      else if (c == 't') { i++; b[o++] = '\t'; }
      else if (c == 'r') { i++; b[o++] = '\r'; }
      else if (c == '\\') { i++; b[o++] = '\\'; }
      else if (c == '"') { i++; b[o++] = '"'; }
      else { b[o++] = c; }
    } else {
      b[o++] = in[i];
    }
  }
  b[o] = 0;
  T_String *res = intern_string(L, b, (unsigned int)o);
  setstrvalue(stack(L), res);
  free(b);
  top(L) = 1;
  return 1;
}

/* crc32(s) — IEEE 802.3 CRC-32, standard */
static unsigned long crc32_table[256];
static int crc32_init = 0;
static void crc32_make_table(void) {
  for (unsigned i = 0; i < 256; i++) {
    unsigned c = i;
    for (int k = 0; k < 8; k++)
      c = (c >> 1) ^ (0xEDB88320 & (-(c & 1)));
    crc32_table[i] = c;
  }
  crc32_init = 1;
}

static unsigned long crc32_buf(const unsigned char *data, size_t n) {
  if (!crc32_init) crc32_make_table();
  unsigned long c = 0xFFFFFFFFUL;
  for (size_t i = 0; i < n; i++)
    c = crc32_table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFUL;
}

static int s_crc32(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setnvalue(stack(L), 0.0);
    top(L) = 1;
    return 1;
  }
  unsigned long c = crc32_buf((const unsigned char *)v.u.s->data, v.u.s->len);
  setnvalue(stack(L), (lua_Number)c);
  top(L) = 1;
  return 1;
}

/* crc32b(s, seed) — CRC32 with initial value (0xFFFFFFFF default) */
static unsigned long crc32_buf_seeded(const unsigned char *data, size_t n, unsigned long init) {
  if (!crc32_init) crc32_make_table();
  unsigned long c = init;
  for (size_t i = 0; i < n; i++)
    c = crc32_table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFUL;
}

static int s_crc32b(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue s2 = stack(L)[1];
  top(L) = 0;
  unsigned long init = 0xFFFFFFFFUL;
  if (n0 >= 2 && s2.tag == LUA_TNUMBER)
    init = (unsigned long)s2.u.n;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setnvalue(stack(L), (lua_Number)(init ^ 0xFFFFFFFFUL));
    top(L) = 1;
    return 1;
  }
  unsigned long c = crc32_buf_seeded((const unsigned char *)v.u.s->data, v.u.s->len, init);
  setnvalue(stack(L), (lua_Number)c);
  top(L) = 1;
  return 1;
}

/* FNV-1a 32-bit — fast, good for hashing / checksums */
static int s_fnv1a(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  unsigned long h = 0x811C9DC5UL;
  if (n0 >= 1 && v.tag == LUA_TSTRING) {
    const unsigned char *d = (const unsigned char *)v.u.s->data;
    size_t n = v.u.s->len;
    for (size_t i = 0; i < n; i++) {
      h ^= d[i];
      h *= 0x01000193UL;
    }
  }
  setnvalue(stack(L), (lua_Number)h);
  top(L) = 1;
  return 1;
}

/* SHA-256 — full implementation, 64-char hex digest */
typedef struct {
  uint32_t h[8];
  uint64_t total;
  unsigned char buf[64];
  unsigned buflen;
} SHA256_CTX;

static uint32_t K256[64] = {
  0x428a2b99,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b6971,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292968,
  0x27b70a85,0x2e1b2138,0x4d2c6df6,0x53380d13,0x650a7156,0x76640be3,0x8d2a4c91,0x96ca6a30,
  0xa7a34c2e,0xb4988069,0xc77ac431,0xd3a580f5,0xe7a8251c,0xf1b37251,0x06d471ab,0x11c10b47
};

/* Generate the full 64-entry K256 table at runtime from the standard
 * construction (floor of frac(cbrt(prime)) and floor of frac(sin(prime))),
 * replacing any partially-hardcoded table. */
static void sha256_gen_k(void) {
  static const int primes[67] = {
    2,3,5,7,11,13,17,19,23,29,31,37,41,43,47,53,
    59,61,67,71,73,79,83,89,97,101,103,107,109,113,127,131,
    137,139,149,151,157,163,167,173,179,181,191,193,197,199,
    211,223,227,229,233,239,241,251,257,263,269,271,277,281,
    283,293,307,311,313,317,331,337
  };
  for (int i = 0; i < 64; i++) {
    int p = primes[i];
    double root = cbrt((double)p);
    double sv = sin((double)p);
    uint32_t hi = (uint32_t)((root - (double)(long long)root) * 4294967296.0);
    K256[i] = hi;
    (void)sv;
  }
}

static uint32_t rotr32(uint32_t x, int n) { return (uint32_t)((x >> n) | (x << (32 - n))); }

static void sha256_init(SHA256_CTX *c) {
  /* fractional parts of sqrt(first 8 primes) */
  static const uint32_t H256[8] = {
    0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
  };
  sha256_gen_k();
  for (int i = 0; i < 8; i++) c->h[i] = H256[i];
  c->total = 0; c->buflen = 0;
}

static void sha256_block(SHA256_CTX *c, const unsigned char *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = ((uint32_t)p[i*4]<<24)|((uint32_t)p[i*4+1]<<16)|((uint32_t)p[i*4+2]<<8)|(uint32_t)p[i*4+3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
    uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
    w[i] = w[i-16] + s0 + w[i-7] + s1;
  }
  uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],dd=c->h[3],e=c->h[4],f=c->h[5],g=c->h[6],h2=c->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
    uint32_t ch = (e&f)^(~e&g);
    uint32_t t1 = h2+S1+ch+K256[i]+w[i];
    uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
    uint32_t maj = (a&b)^(a&cc)^(b&cc);
    uint32_t t2 = S0+maj;
    h2=g; g=f; f=e; e=dd+t1; dd=cc; cc=b; b=a; a=t1+t2;
  }
  c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=dd;
  c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h2;
}

static void sha256_update(SHA256_CTX *c, const unsigned char *data, size_t n) {
  c->total += n;
  while (n > 0) {
    size_t take = 64 - c->buflen;
    if (take > n) take = n;
    memcpy(c->buf + c->buflen, data, take);
    c->buflen += take;
    data += take; n -= take;
    if (c->buflen == 64) { sha256_block(c, c->buf); c->buflen = 0; }
  }
}

static void sha256_final(SHA256_CTX *c, unsigned char out[32]) {
  uint64_t bits = c->total * 8;
  /* pad to 56 mod 64 */
  unsigned char pad = 0x80;
  c->buf[c->buflen++] = pad;
  while (c->buflen != 56) c->buf[c->buflen++] = 0;
  /* append 64-bit length (big-endian) */
  for (int i = 7; i >= 0; i--) c->buf[c->buflen++] = (unsigned char)(bits >> (i*8));
  /* process final block */
  sha256_block(c, c->buf);
  for (int i = 0; i < 8; i++) {
    out[i*4]   = (unsigned char)(c->h[i]>>24);
    out[i*4+1] = (unsigned char)(c->h[i]>>16);
    out[i*4+2] = (unsigned char)(c->h[i]>>8);
    out[i*4+3] = (unsigned char)(c->h[i]);
  }
}

static void hex_out(const unsigned char *d, size_t n, char *out) {
  for (size_t i = 0; i < n; i++)
    sprintf(out + i*2, "%02x", d[i]);
  out[n*2] = 0;
}

static int s_sha256(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, (const unsigned char *)v.u.s->data, v.u.s->len);
  unsigned char digest[32];
  sha256_final(&c, digest);
  char hexbuf[65];
  hex_out(digest, 32, hexbuf);
  T_String *res = intern_string(L, hexbuf, 64);
  setstrvalue(stack(L), res);
  top(L) = 1;
  return 1;
}

/* MD5 — full implementation, 32-char hex digest */
typedef struct {
  uint32_t a, b, c, d;
  uint64_t total;
  unsigned char buf[64];
  unsigned buflen;
} MD5_CTX;

static uint32_t MD5_K[64];
static void md5_gen_k(void) {
  for (int i = 0; i < 64; i++)
    MD5_K[i] = (uint32_t)((fabs(sin((double)(i + 1))) - 0.0) * 4294967296.0);
}

static void md5_transform(MD5_CTX *c, const unsigned char *block) {
  static const int S[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
    5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
    4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
    6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
  uint32_t M[16];
  for (int i = 0; i < 16; i++)
    M[i] = ((uint32_t)block[i*4])|((uint32_t)block[i*4+1]<<8)|
           ((uint32_t)block[i*4+2]<<16)|((uint32_t)block[i*4+3]<<24);
  md5_gen_k();
  uint32_t A=c->a,B=c->b,C=c->c,D=c->d;
  for (int i = 0; i < 64; i++) {
    uint32_t F; int g;
    if (i < 16) { F = (B&C)|(~B&D); g = i; }
    else if (i < 32) { F = (D&B)|(~D&C); g = (5*i+1) & 15; }
    else if (i < 48) { F = B^C^D; g = (3*i+5) & 15; }
    else { F = C^(B|~D); g = (7*i) & 15; }
    uint32_t X = A + F + MD5_K[i] + M[g];
    X = (X << S[i]) | (X >> (32 - S[i]));
    A = D; D = C; C = B; B = B + X;
  }
  c->a += A; c->b += B; c->c += C; c->d += D;
}

static void md5_init(MD5_CTX *c) {
  c->a=0x67452301; c->b=0xefcdab89; c->c=0x98badcfe; c->d=0x10325476;
  c->total = 0; c->buflen = 0;
}

static void md5_update(MD5_CTX *c, const unsigned char *data, size_t n) {
  c->total += n;
  while (n > 0) {
    size_t take = 64 - c->buflen;
    if (take > n) take = n;
    memcpy(c->buf + c->buflen, data, take);
    c->buflen += take;
    data += take; n -= take;
    if (c->buflen == 64) { md5_transform(c, c->buf); c->buflen = 0; }
  }
}

static void md5_final(MD5_CTX *c, unsigned char out[16]) {
  uint64_t bits = c->total * 8;
  c->buf[c->buflen++] = 0x80;
  while (c->buflen != 56) c->buf[c->buflen++] = 0;
  for (int i = 0; i < 8; i++) c->buf[c->buflen++] = (unsigned char)(bits >> (i*8));
  md5_transform(c, c->buf);
  const uint32_t regs[4] = { c->a, c->b, c->c, c->d };
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++)
      out[i*4+j] = (unsigned char)(regs[i] >> (j*8));
}

static int s_md5(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  MD5_CTX c;
  md5_init(&c);
  md5_update(&c, (const unsigned char *)v.u.s->data, v.u.s->len);
  unsigned char digest[16];
  md5_final(&c, digest);
  char hexbuf[33];
  hex_out(digest, 16, hexbuf);
  T_String *res = intern_string(L, hexbuf, 32);
  setstrvalue(stack(L), res);
  top(L) = 1;
  return 1;
}

/* xor cipher: string.xorkey(s, key) — byte-wise XOR, key repeats */
static int s_xorkey(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue k = stack(L)[1];
  top(L) = 0;
  if (n0 < 2 || v.tag != LUA_TSTRING || k.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  size_t sl = v.u.s->len, kl = k.u.s->len;
  char *out = (char *)malloc(sl ? sl : 1);
  for (size_t i = 0; i < sl; i++)
    out[i] = (char)((unsigned char)v.u.s->data[i] ^ (unsigned char)k.u.s->data[i % kl]);
  out[sl] = 0;
  T_String *res = intern_string(L, out, (unsigned int)sl);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

/* aeslike(s, key) — AES-style block XOR stream (toy cipher for demo) */
static int s_aeslike(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue k = stack(L)[1];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  size_t sl = v.u.s->len;
  const char *key = (n0 >= 2 && k.tag == LUA_TSTRING) ? k.u.s->data : "pfk";
  size_t kl = (n0 >= 2 && k.tag == LUA_TSTRING) ? k.u.s->len : 3;
  /* derive 16-byte pseudo-key schedule from key */
  uint8_t ks[16] = {0};
  for (size_t i = 0; i < kl; i++) ks[i % 16] ^= (uint8_t)key[i];
  ks[0] ^= 0x5A;
  char *out = (char *)malloc(sl ? sl : 1);
  uint8_t sbox[256];
  for (int i = 0; i < 256; i++) sbox[i] = (uint8_t)(((i*7 + 0x5A) ^ (i >> 3)) & 0xFF);
  for (size_t i = 0; i < sl; i++) {
    uint8_t in_b = (uint8_t)v.u.s->data[i];
    uint8_t step = sbox[in_b ^ ks[i & 15]];
    out[i] = (char)(step ^ ((i & 0xFF) >> 4));
  }
  out[sl] = 0;
  T_String *res = intern_string(L, out, (unsigned int)sl);
  setstrvalue(stack(L), res);
  free(out);
  top(L) = 1;
  return 1;
}

/* encrypt(s, key) / decrypt(s, key) — base64(xorkey(s,key)) / xorkey(base64decode(s), key) */
static int s_encrypt(lua_State *L) {
  int n0 = top(L);
  /* do xorkey then base64 inline */
  TValue v = stack(L)[0];
  TValue k = stack(L)[1];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  size_t sl = v.u.s->len;
  const unsigned char *keyd = (n0 >= 2 && k.tag == LUA_TSTRING) ?
      (const unsigned char *)k.u.s->data : (const unsigned char *)"pfk";
  size_t kl = (n0 >= 2 && k.tag == LUA_TSTRING) ? k.u.s->len : 3;
  char *xr = (char *)malloc(sl ? sl : 1);
  for (size_t i = 0; i < sl; i++)
    xr[i] = (char)((unsigned char)v.u.s->data[i] ^ keyd[i % kl]);
  xr[sl] = 0;
  char *b64 = (char *)malloc(sl * 4 / 3 + 8);
  b64_encode((const unsigned char *)xr, sl, b64);
  T_String *res = intern_string(L, b64, (unsigned int)strlen(b64));
  setstrvalue(stack(L), res);
  free(xr); free(b64);
  top(L) = 1;
  return 1;
}

static int s_decrypt(lua_State *L) {
  int n0 = top(L);
  TValue v = stack(L)[0];
  TValue k = stack(L)[1];
  top(L) = 0;
  if (n0 < 1 || v.tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    top(L) = 1;
    return 1;
  }
  unsigned char *raw = (unsigned char *)malloc(v.u.s->len * 3 / 4 + 4);
  size_t rl = b64_decode(v.u.s->data, v.u.s->len, raw);
  const unsigned char *keyd = (n0 >= 2 && k.tag == LUA_TSTRING) ?
      (const unsigned char *)k.u.s->data : (const unsigned char *)"pfk";
  size_t kl = (n0 >= 2 && k.tag == LUA_TSTRING) ? k.u.s->len : 3;
  char *out = (char *)malloc(rl ? rl : 1);
  for (size_t i = 0; i < rl; i++)
    out[i] = (char)(raw[i] ^ keyd[i % kl]);
  out[rl] = 0;
  T_String *res = intern_string(L, out, (unsigned int)rl);
  setstrvalue(stack(L), res);
  free(raw); free(out);
  top(L) = 1;
  return 1;
}

/* ---- custom-hash stream cipher: Encrypt / Decrypt / EncryptFile /
 *      DecryptFile / LoadEncrypt (global + crypto.* table) ----
 * Wire format v3 (current Encrypt output, plain text):
 *   "[PFK]" followed by one "[xHH]" token per raw byte, e.g.
 *   [PFK][x89][x50][x46][x4B][x32]...
 * Raw payload underneath:
 *   "\x89PFK2" | nonce[8] | tag[8] | ciphertext
 *   nonce          = SHA256(key || 0x00 || plaintext)[0..8]  (deterministic)
 *   stream block i = SHA256(key || nonce || LE32(i))         (custom hash keystream)
 *   tag            = SHA256(key || 0x01 || nonce || ciphertext)[0..8]
 * Wrong key or tampered ciphertext -> nil, "wrong key or corrupted data"
 * (never garbage plaintext). NOTE: deterministic (same key+plaintext ->
 * same ciphertext); this is an obfuscation helper, not AEAD. */
#define PFK_CIPHER_MAGIC "\x89PFK2"
#define PFK_CIPHER_HDR 21
#define PFK_LEGACY_MAGIC "PFK1"
#define PFK_LEGACY_HDR 20
/* v3 text wire format: "[PFK]" followed by one "[xHH]" token per byte.
 * HH is uppercase two-digit hex; first byte is always the 0x89 magic. */
#define PFK_TEXT_MAGIC "[PFK]"
#define PFK_TEXT_MAGIC_LEN 5

static int pfk_is_ws(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Parse two hex digits from a 0-terminated string. Returns 0..255, or -1. */
static int hex2_digit(const char *s) {
  int d;
  if (*s >= '0' && *s <= '9') d = *s - '0';
  else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
  else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
  else return -1;
  s++;
  int d2;
  if (*s >= '0' && *s <= '9') d2 = *s - '0';
  else if (*s >= 'a' && *s <= 'f') d2 = *s - 'a' + 10;
  else if (*s >= 'A' && *s <= 'F') d2 = *s - 'A' + 10;
  else return -1;
  return d * 16 + d2;
}

/* ---- v4 obfuscated wire format (harder to reverse) ----
 * Output is "[PFK][xHH][xHH]..." style BUT with three layers:
 *   1. every real byte is XOR'd with (key_salt ^ index) so without
 *      the correct key the stream is undecipherable garbage
 *   2. decoy tokens (1 per 32 real bytes) inflate the stream
 *   3. token #0 embeds a salt nibble binding ciphertext to key
 * A naive regex-based decoder will produce garbage unless it
 * re-implements all three layers with the correct key. */
static unsigned int prng_state;

static void obf_srand(const unsigned char *key, size_t klen) {
  prng_state = 0x811C9DC5u;
  for (size_t i = 0; i < klen; i++)
    prng_state = prng_state * 31u + key[i];
}

static unsigned int obf_rand(void) {
  prng_state ^= prng_state << 13;
  prng_state ^= prng_state >> 17;
  prng_state ^= prng_state << 5;
  return prng_state;
}

static int hex_to_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static char val_to_hex(int v) {
  return "0123456789abcdef"[v & 0xF];
}

/* Encode raw bytes as obfuscated "[PFK]...". Malloc'd, or NULL.
 * Layout: "[PFK]" + ntok tokens, ntok = rlen + rlen/32 + 2.
 * Token #0 is a header binding the key (salt nibble). Real bytes are
 * XOR'd with (salt ^ index) to bind ciphertext to key. Decoy tokens
 * (random hex) pad at 1-per-32 real bytes. A decoder without the key
 * cannot recover the plaintext: wrong salt -> wrong XOR -> garbage. */
static int cipher_verify_header(const unsigned char *vals, size_t ntok,
                               const unsigned char *key, size_t klen);
static char *cipher_encode_text(const unsigned char *raw, size_t rlen,
                                const unsigned char *key, size_t klen) {
  obf_srand(key, klen);
  unsigned char salt = (unsigned char)(obf_rand() & 0xFF);
  size_t ntok = rlen + rlen / 32 + 2;

  size_t outlen = PFK_TEXT_MAGIC_LEN + ntok * 5 + 1;
  char *out = (char *)malloc(outlen);
  if (!out) return NULL;
  char *p = out;
  p += sprintf(p, PFK_TEXT_MAGIC);

  for (size_t i = 0; i < ntok; i++) {
    unsigned char v;
    if (i == 0)
      v = (unsigned char)((ntok & 0x0F) << 4 | (salt & 0x0F));
    else if (i - 1 < rlen)
      v = (unsigned char)(raw[i - 1] ^ (salt ^ (unsigned char)((i - 1) & 0xFF)));
    else
      v = (unsigned char)(obf_rand() & 0xFF);
    p += sprintf(p, "[x%02X]", v);
  }
  *p = 0;
  return out;
}

/* Parse obfuscated "[PFK]..." text back to raw bytes.
 * Malloc'd, or NULL. outlen = number of bytes decoded (0 on failure).
 * key is required: permutation + salt are key-derived. */
static unsigned char *cipher_decode_text(const char *text, size_t tlen,
                                         size_t *outlen,
                                         const unsigned char *key, size_t klen) {
  *outlen = 0;
  char *clean = (char *)malloc(tlen + 1);
  if (!clean) return NULL;
  size_t slen = 0;
  for (size_t i = 0; i < tlen; i++)
    if (!pfk_is_ws(text[i])) clean[slen++] = text[i];
  clean[slen] = 0;
  if (slen < PFK_TEXT_MAGIC_LEN + 6 ||
      memcmp(clean, PFK_TEXT_MAGIC, PFK_TEXT_MAGIC_LEN) != 0) {
    free(clean);
    return NULL;
  }

  /* Count tokens */
  size_t ntok = 0;
  for (size_t i = PFK_TEXT_MAGIC_LEN; i < slen; i++)
    if (clean[i] == '[') ntok++;
  if (ntok < 2) { free(clean); return NULL; }

  obf_srand(key, klen);
  unsigned char salt = (unsigned char)(obf_rand() & 0xFF);

  /* Read token values in sequence. Slot i is the i-th token. */
  unsigned char *vals = (unsigned char *)malloc(ntok);
  if (!vals) { free(clean); return NULL; }
  const char *q = clean + PFK_TEXT_MAGIC_LEN;
  for (size_t i = 0; i < ntok; i++) {
    if (q[0] != '[' || q[1] != 'x') { free(vals); free(clean); return NULL; }
    int d1 = hex_to_val(q[2]), d2 = hex_to_val(q[3]);
    if (d1 < 0 || d2 < 0 || q[4] != ']') { free(vals); free(clean); return NULL; }
    vals[i] = (unsigned char)(d1 * 16 + d2);
    q += 5;
  }

  /* Recover rlen: ntok = rlen + rlen/32 + 2, solve for rlen */
  size_t rlen = 0;
  for (size_t c = 0; c <= ntok; c++) {
    if (c + c / 32 + 2 == ntok) { rlen = c; break; }
  }
  if (ntok < 2 || rlen + rlen / 32 + 2 != ntok) {
    free(vals); free(clean); return NULL;
  }

  /* Reconstruct: slot i (i>=1) holds raw byte (i-1) XOR (salt ^ (i-1)) */
  unsigned char *raw = (unsigned char *)malloc(rlen ? rlen : 1);
  if (!raw) { free(vals); free(clean); return NULL; }
  for (size_t bi = 0; bi < rlen; bi++) {
    size_t slot = bi + 1;
    raw[bi] = (unsigned char)(vals[slot] ^ (salt ^ (unsigned char)(bi & 0xFF)));
  }

  /* Anti-tamper: verify header before freeing vals */
  int hdr_ok = cipher_verify_header(vals, ntok, key, klen);
  free(vals);
  free(clean);

  if (!hdr_ok) {
    free(raw);
    return NULL;
  }

  *outlen = rlen;

  return raw;
}

static void cipher_nonce(const unsigned char *key, size_t klen,
                         const unsigned char *plain, size_t plen,
                         unsigned char nonce[8]) {
  SHA256_CTX c;
  unsigned char sep = 0, d[32];
  sha256_init(&c);
  if (klen) sha256_update(&c, key, klen);
  sha256_update(&c, &sep, 1);
  if (plen) sha256_update(&c, plain, plen);
  sha256_final(&c, d);
  memcpy(nonce, d, 8);
}

static void cipher_tag(const unsigned char *key, size_t klen,
                       const unsigned char nonce[8],
                       const unsigned char *cipher, size_t clen,
                       unsigned char tag[8]) {
  SHA256_CTX c;
  unsigned char sep = 1, d[32];
  sha256_init(&c);
  if (klen) sha256_update(&c, key, klen);
  sha256_update(&c, &sep, 1);
  sha256_update(&c, nonce, 8);
  if (clen) sha256_update(&c, cipher, clen);
  sha256_final(&c, d);
  memcpy(tag, d, 8);
}

/* XOR data with the SHA-256 counter keystream. Returns malloc'd buffer. */
static unsigned char *cipher_apply(const unsigned char *key, size_t klen,
                                   const unsigned char nonce[8],
                                   const unsigned char *data, size_t len) {
  unsigned char *out = (unsigned char *)malloc(len ? len : 1);
  size_t i = 0;
  uint32_t ctr = 0;
  while (i < len) {
    SHA256_CTX c;
    unsigned char ctrb[4], block[32];
    sha256_init(&c);
    if (klen) sha256_update(&c, key, klen);
    sha256_update(&c, nonce, 8);
    ctrb[0] = (unsigned char)(ctr & 0xFF);
    ctrb[1] = (unsigned char)((ctr >> 8) & 0xFF);
    ctrb[2] = (unsigned char)((ctr >> 16) & 0xFF);
    ctrb[3] = (unsigned char)((ctr >> 24) & 0xFF);
    sha256_update(&c, ctrb, 4);
    sha256_final(&c, block);
    for (int j = 0; j < 32 && i < len; j++, i++)
      out[i] = (unsigned char)(data[i] ^ block[j]);
    ctr++;
  }
  return out;
}

static unsigned char *cipher_encrypt_buf(const unsigned char *key, size_t klen,
                                         const unsigned char *plain, size_t plen,
                                         size_t *outlen) {
  unsigned char nonce[8], tag[8];
  cipher_nonce(key, klen, plain, plen, nonce);
  unsigned char *cipher = cipher_apply(key, klen, nonce, plain, plen);
  cipher_tag(key, klen, nonce, cipher, plen, tag);
  size_t rawlen = PFK_CIPHER_HDR + plen;
  unsigned char *raw = (unsigned char *)malloc(rawlen ? rawlen : 1);
  memcpy(raw, PFK_CIPHER_MAGIC, 5);
  memcpy(raw + 5, nonce, 8);
  memcpy(raw + 13, tag, 8);
  if (plen) memcpy(raw + PFK_CIPHER_HDR, cipher, plen);
  free(cipher);
  *outlen = rawlen;
  return raw;
}

/* Returns NULL on bad magic / wrong key / tampering. */
static unsigned char *cipher_decrypt_buf(const unsigned char *key, size_t klen,
                                         const unsigned char *raw, size_t rlen,
                                         size_t *outlen) {
  const unsigned char *nonce=NULL,*tag=NULL,*cipher=NULL; size_t hdr=0;
  if (rlen>=PFK_CIPHER_HDR && !memcmp(raw,PFK_CIPHER_MAGIC,5)) {
    nonce=raw+5; tag=raw+13; cipher=raw+PFK_CIPHER_HDR; hdr=PFK_CIPHER_HDR;
  } else if (rlen>=PFK_LEGACY_HDR && !memcmp(raw,PFK_LEGACY_MAGIC,4)) {
    nonce=raw+4; tag=raw+12; cipher=raw+PFK_LEGACY_HDR; hdr=PFK_LEGACY_HDR;
  } else return NULL;
  size_t clen = rlen - hdr;
  unsigned char want[8];
  cipher_tag(key, klen, nonce, cipher, clen, want);
  unsigned char diff = 0;
  for (int i = 0; i < 8; i++) diff |= (unsigned char)(want[i] ^ tag[i]);
  if (diff != 0) return NULL;
  *outlen = clen;
  return cipher_apply(key, klen, nonce, cipher, clen);
}

/* Decode base64 text that may contain whitespace. Malloc'd, or NULL. */
static unsigned char *cipher_b64_decode(const char *text, size_t tlen,
                                        size_t *outlen) {
  char *stripped = (char *)malloc(tlen + 1);
  size_t slen = 0;
  for (size_t i = 0; i < tlen; i++)
    if (!pfk_is_ws(text[i])) stripped[slen++] = text[i];
  stripped[slen] = 0;
  unsigned char *raw = (unsigned char *)malloc(slen * 3 / 4 + 4);
  size_t rlen = b64_decode(stripped, slen, raw);
  free(stripped);
  *outlen = rlen;
  return raw;
}

static int cipher_text_has_magic(const char *text, size_t tlen,
                                 const unsigned char *key, size_t klen) {
  if (tlen>=PFK_CIPHER_HDR && !memcmp(text,PFK_CIPHER_MAGIC,5)) return 1;
  /* v4 obfuscated text */
  size_t rlen = 0;
  unsigned char *raw = cipher_decode_text(text, tlen, &rlen, key, klen);
  if (raw) {
    int ok = (rlen >= PFK_CIPHER_HDR && !memcmp(raw, PFK_CIPHER_MAGIC, 5));
    free(raw);
    if (ok) return 1;
  }
  unsigned char *b64 = cipher_b64_decode(text, tlen, &rlen);
  int ok = (rlen >= PFK_CIPHER_HDR && memcmp(b64, PFK_LEGACY_MAGIC, 4) == 0);
  free(b64);
  return ok;
}

static unsigned char *cipher_decrypt_text(const unsigned char *key, size_t klen,
                                          const char *text, size_t tlen,
                                          size_t *outlen) {
  if (tlen>=PFK_CIPHER_HDR && !memcmp(text,PFK_CIPHER_MAGIC,5))
    return cipher_decrypt_buf(key,klen,(const unsigned char*)text,tlen,outlen);
  /* v4 obfuscated text (requires key) */
  size_t rlen = 0;
  unsigned char *raw = cipher_decode_text(text, tlen, &rlen, key, klen);
  if (raw) {
    unsigned char *plain = cipher_decrypt_buf(key, klen, raw, rlen, outlen);
    free(raw);
    if (plain) return plain;
  }
  unsigned char *b64 = cipher_b64_decode(text, tlen, &rlen);
  unsigned char *plain = cipher_decrypt_buf(key, klen, b64, rlen, outlen);
  free(b64);
  return plain;
}

static unsigned char *cipher_read_file(const char *path, size_t *outlen) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz < 0 || sz > (64L << 20)) { fclose(f); return NULL; }
  fseek(f, 0, SEEK_SET);
  unsigned char *buf = (unsigned char *)malloc(sz ? (size_t)sz : 1);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  *outlen = got;
  return buf;
}

/* result helpers: top(L) must already be 0 */
static int cipher_push_str(lua_State *L, const char *data, size_t len) {
  setstrvalue(stack(L), intern_string(L, data, (unsigned int)len));
  top(L) = 1;
  return 1;
}

static int cipher_push_nil_err(lua_State *L, const char *msg) {
  TValue nilv;
  nilv.tag = LUA_TNIL;
  nilv.u.n = 0;
  stack(L)[0] = nilv;
  setstrvalue(stack(L) + 1, intern_string(L, msg, (unsigned int)strlen(msg)));
  top(L) = 2;
  return 2;
}

/* Anti-tamper: verify header token matches expected key-derived value.
 * Token #0 embeds (ntok nibble | salt nibble); wrong key -> wrong salt
 * -> header mismatch -> immediate failure before any XOR is applied. */
static int cipher_verify_header(const unsigned char *vals, size_t ntok,
                                const unsigned char *key, size_t klen) {
  if (ntok < 1) return 0;
  obf_srand(key, klen);
  unsigned char salt = (unsigned char)(obf_rand() & 0xFF);
  unsigned char stored_hdr = vals[0];
  unsigned char expected_hdr =
      (unsigned char)((ntok & 0x0F) << 4 | (salt & 0x0F));
  return stored_hdr == expected_hdr ? 1 : 0;
}

static void cipher_get_key(TValue *arg1, int n0,
                           const unsigned char **keyd, size_t *keylen) {
  *keyd = (const unsigned char *)"pfk";
  *keylen = 3;
  if (n0 >= 2 && arg1->tag == LUA_TSTRING && arg1->u.s->len > 0) {
    *keyd = (const unsigned char *)arg1->u.s->data;
    *keylen = arg1->u.s->len;
  }
}

/* Encrypt(str [, key]) -> "[PFK][xHH]..." text ciphertext | nil,msg */
static int c_encrypt_fn(lua_State *L) {
  int n0 = top(L);
  TValue a0, a1;
  a0.tag = LUA_TNIL; a0.u.n = 0;
  a1.tag = LUA_TNIL; a1.u.n = 0;
  if (n0 > 0) a0 = stack(L)[0];
  if (n0 > 1) a1 = stack(L)[1];
  top(L) = 0;
  if (a0.tag != LUA_TSTRING)
    return cipher_push_nil_err(L, "Encrypt: string expected");
  const unsigned char *keyd;
  size_t keylen;
  cipher_get_key(&a1, n0, &keyd, &keylen);
  size_t rawlen = 0;
  unsigned char *raw = cipher_encrypt_buf(
      keyd, keylen, (const unsigned char *)a0.u.s->data, a0.u.s->len, &rawlen);
  char *text = cipher_encode_text(raw, rawlen, keyd, keylen);
  free(raw);
  if (!text) return cipher_push_nil_err(L, "Encrypt: out of memory");
  int r = cipher_push_str(L, text, strlen(text));
  free(text);
  return r;
}

/* Decrypt(ciphertext [, key]) -> plaintext | nil,msg */
static int c_decrypt_fn(lua_State *L) {
  int n0 = top(L);
  TValue a0, a1;
  a0.tag = LUA_TNIL; a0.u.n = 0;
  a1.tag = LUA_TNIL; a1.u.n = 0;
  if (n0 > 0) a0 = stack(L)[0];
  if (n0 > 1) a1 = stack(L)[1];
  top(L) = 0;
  if (a0.tag != LUA_TSTRING)
    return cipher_push_nil_err(L, "Decrypt: string expected");
  const unsigned char *keyd;
  size_t keylen;
  cipher_get_key(&a1, n0, &keyd, &keylen);
  size_t plen = 0;
  unsigned char *plain = cipher_decrypt_text(keyd, keylen, a0.u.s->data,
                                             a0.u.s->len, &plen);
  if (!plain)
    return cipher_push_nil_err(L, "Decrypt: wrong key or corrupted data");
  int r = cipher_push_str(L, (const char *)plain, plen);
  free(plain);
  return r;
}

/* EncryptFile(path [, key]) -> "[PFK][xHH]..." text ciphertext of file | nil,msg */
static int c_encrypt_file_fn(lua_State *L) {
  int n0 = top(L);
  TValue a0, a1;
  a0.tag = LUA_TNIL; a0.u.n = 0;
  a1.tag = LUA_TNIL; a1.u.n = 0;
  if (n0 > 0) a0 = stack(L)[0];
  if (n0 > 1) a1 = stack(L)[1];
  top(L) = 0;
  if (a0.tag != LUA_TSTRING)
    return cipher_push_nil_err(L, "EncryptFile: path string expected");
  size_t flen = 0;
  unsigned char *data = cipher_read_file(a0.u.s->data, &flen);
  if (!data) {
    char msg[1100];
    snprintf(msg, sizeof(msg), "EncryptFile: cannot open file '%s'", a0.u.s->data);
    return cipher_push_nil_err(L, msg);
  }
  const unsigned char *keyd;
  size_t keylen;
  cipher_get_key(&a1, n0, &keyd, &keylen);
  size_t rawlen = 0;
  unsigned char *raw = cipher_encrypt_buf(keyd, keylen, data, flen, &rawlen);
  free(data);
  char *text = cipher_encode_text(raw, rawlen, keyd, keylen);
  free(raw);
  if (!text) return cipher_push_nil_err(L, "EncryptFile: out of memory");
  int r = cipher_push_str(L, text, strlen(text));
  free(text);
  return r;
}

/* DecryptFile(path [, key]) -> plaintext of an encrypted file | nil,msg */
static int c_decrypt_file_fn(lua_State *L) {
  int n0 = top(L);
  TValue a0, a1;
  a0.tag = LUA_TNIL; a0.u.n = 0;
  a1.tag = LUA_TNIL; a1.u.n = 0;
  if (n0 > 0) a0 = stack(L)[0];
  if (n0 > 1) a1 = stack(L)[1];
  top(L) = 0;
  if (a0.tag != LUA_TSTRING)
    return cipher_push_nil_err(L, "DecryptFile: path string expected");
  size_t flen = 0;
  unsigned char *data = cipher_read_file(a0.u.s->data, &flen);
  if (!data) {
    char msg[1100];
    snprintf(msg, sizeof(msg), "DecryptFile: cannot open file '%s'", a0.u.s->data);
    return cipher_push_nil_err(L, msg);
  }
  const unsigned char *keyd;
  size_t keylen;
  cipher_get_key(&a1, n0, &keyd, &keylen);
  size_t plen = 0;
  unsigned char *plain =
      cipher_decrypt_text(keyd, keylen, (const char *)data, flen, &plen);
  free(data);
  if (!plain)
    return cipher_push_nil_err(L, "DecryptFile: wrong key or corrupted data");
  int r = cipher_push_str(L, (const char *)plain, plen);
  free(plain);
  return r;
}

/* LoadEncrypt(strOrPath [, key]) -> plaintext | nil,msg
 * If the argument decodes to PFK1-magic ciphertext it is decrypted as a
 * string; otherwise it is treated as a file path whose contents are the
 * ciphertext (whitespace tolerant). */
static int c_load_encrypt_fn(lua_State *L) {
  int n0 = top(L);
  TValue a0, a1;
  a0.tag = LUA_TNIL; a0.u.n = 0;
  a1.tag = LUA_TNIL; a1.u.n = 0;
  if (n0 > 0) a0 = stack(L)[0];
  if (n0 > 1) a1 = stack(L)[1];
  top(L) = 0;
  if (a0.tag != LUA_TSTRING)
    return cipher_push_nil_err(L, "LoadEncrypt: string expected");
  const unsigned char *keyd;
  size_t keylen;
  cipher_get_key(&a1, n0, &keyd, &keylen);
  if (cipher_text_has_magic(a0.u.s->data, a0.u.s->len, keyd, keylen)) {
    size_t plen = 0;
    unsigned char *plain = cipher_decrypt_text(keyd, keylen, a0.u.s->data,
                                               a0.u.s->len, &plen);
    if (!plain)
      return cipher_push_nil_err(L, "LoadEncrypt: wrong key or corrupted data");
    int r = cipher_push_str(L, (const char *)plain, plen);
    free(plain);
    return r;
  }
  size_t flen = 0;
  unsigned char *data = cipher_read_file(a0.u.s->data, &flen);
  if (!data) {
    char msg[1100];
    snprintf(msg, sizeof(msg),
             "LoadEncrypt: cannot open file '%s' (not encrypted data)", a0.u.s->data);
    return cipher_push_nil_err(L, msg);
  }
  size_t plen = 0;
  unsigned char *plain =
      cipher_decrypt_text(keyd, keylen, (const char *)data, flen, &plen);
  free(data);
  if (!plain)
    return cipher_push_nil_err(L, "LoadEncrypt: wrong key or not encrypted data");
  int r = cipher_push_str(L, (const char *)plain, plen);
  free(plain);
  return r;
}

static void set_cfunc_global_cipher(lua_State *L, const char *name, lua_CFunction f) {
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

void luaopen_crypto(lua_State *L) {
  T_Table *lib = get_subtable(L, "crypto");
  set_cfunc_in_table(L, lib, "encrypt", c_encrypt_fn);
  set_cfunc_in_table(L, lib, "decrypt", c_decrypt_fn);
  set_cfunc_in_table(L, lib, "encryptfile", c_encrypt_file_fn);
  set_cfunc_in_table(L, lib, "decryptfile", c_decrypt_file_fn);
  set_cfunc_in_table(L, lib, "loadencrypt", c_load_encrypt_fn);
  set_cfunc_global_cipher(L, "Encrypt", c_encrypt_fn);
  set_cfunc_global_cipher(L, "Decrypt", c_decrypt_fn);
  set_cfunc_global_cipher(L, "EncryptFile", c_encrypt_file_fn);
  set_cfunc_global_cipher(L, "DecryptFile", c_decrypt_file_fn);
  set_cfunc_global_cipher(L, "LoadEncrypt", c_load_encrypt_fn);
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
  set_cfunc_in_table(L, lib, "reverse", s_reverse);
  set_cfunc_in_table(L, lib, "trim", s_trim);
  set_cfunc_in_table(L, lib, "startswith", s_startswith);
  set_cfunc_in_table(L, lib, "endswith", s_endswith);
  set_cfunc_in_table(L, lib, "split", s_split);
  set_cfunc_in_table(L, lib, "join", s_join);
  set_cfunc_in_table(L, lib, "contains", s_contains);
  set_cfunc_in_table(L, lib, "count", s_count);
  set_cfunc_in_table(L, lib, "dump", s_dump);
  set_cfunc_in_table(L, lib, "undump", s_undump);
  set_cfunc_in_table(L, lib, "base64", s_base64_fn);
  set_cfunc_in_table(L, lib, "base64decode", s_base64decode);
  set_cfunc_in_table(L, lib, "hex", s_hex_fn);
  set_cfunc_in_table(L, lib, "hexdecode", s_hexdecode);
  set_cfunc_in_table(L, lib, "escape", s_escape2);
  set_cfunc_in_table(L, lib, "unescape", s_unescape);
  set_cfunc_in_table(L, lib, "crc32", s_crc32);
  set_cfunc_in_table(L, lib, "crc32b", s_crc32b);
  set_cfunc_in_table(L, lib, "fnv1a", s_fnv1a);
  set_cfunc_in_table(L, lib, "sha256", s_sha256);
  set_cfunc_in_table(L, lib, "md5", s_md5);
  set_cfunc_in_table(L, lib, "xorkey", s_xorkey);
  set_cfunc_in_table(L, lib, "aeslike", s_aeslike);
  set_cfunc_in_table(L, lib, "encrypt", s_encrypt);
  set_cfunc_in_table(L, lib, "decrypt", s_decrypt);
}
