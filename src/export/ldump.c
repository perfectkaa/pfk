/* ldump.c — PFK bytecode persistence (dump / undump of Proto trees).
 *
 * File format (all integers little/host-endian as written; header
 * records sizes + an endianness probe so foreign files are rejected):
 *
 *   "\x1bPFK"  magic (4 bytes)
 *   u8  format version (PFKC_FORMAT)
 *   u8  sizeof(int), u8 sizeof(double), u8 sizeof(Bytecode)
 *   i32 endianness probe 0x01020304
 *   f64 number probe 370.5
 *   Proto (recursive)
 *
 * Proto:
 *   str  name            (i32 len, -1 = NULL, then bytes)
 *   i32  linedefined, numparams, is_vararg
 *   i32  ncode, then ncode * Bytecode
 *   i32  nconst, then per const: u8 tag + payload
 *          NIL: -, BOOLEAN: i32, NUMBER: f64, STRING: str
 *   i32  nupvals, then nupvals * (u8 instack, i32 idx)
 *   i32  nprotos, then nprotos * Proto
 *
 * The loader never trusts a length: every count is range-checked and
 * every read is bounds-checked against the input buffer.  Opcodes are
 * validated (< OP_NUM) and OP_LOADK / OP_CLOSURE operands are checked
 * against the constant / proto tables.
 */
#include "lua.h"
#include "lcore.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PFKC_MAGIC   "\x1bPFK"
#define PFKC_FORMAT  1
#define PFKC_MAXN    (1 << 24)
#define PFKC_MAXDEPTH 200

/* ---------------- dump ---------------- */
typedef struct { FILE *f; int err; } DumpState;

static void d_bytes(DumpState *D, const void *p, size_t n) {
  if (D->err || n == 0) return;
  if (fwrite(p, 1, n, D->f) != n) D->err = 1;
}
static void d_u8(DumpState *D, unsigned char v) { d_bytes(D, &v, 1); }
static void d_int(DumpState *D, int v) { d_bytes(D, &v, sizeof v); }
static void d_num(DumpState *D, double v) { d_bytes(D, &v, sizeof v); }
static void d_str(DumpState *D, const char *s, int len) {
  if (!s) { d_int(D, -1); return; }
  d_int(D, len);
  d_bytes(D, s, (size_t)len);
}

static void d_proto(DumpState *D, const Proto *p) {
  d_str(D, p->name, p->name ? (int)strlen(p->name) : 0);
  d_int(D, p->linedefined);
  d_int(D, p->numparams);
  d_int(D, p->is_vararg);
  d_int(D, p->ncode);
  d_bytes(D, p->code, sizeof(Bytecode) * (size_t)p->ncode);
  d_int(D, p->nconst);
  for (int i = 0; i < p->nconst; i++) {
    const Const *k = &p->k[i];
    d_u8(D, (unsigned char)k->tag);
    switch (k->tag) {
      case LUA_TBOOLEAN: d_int(D, k->u.b); break;
      case LUA_TNUMBER:  d_num(D, k->u.n); break;
      case LUA_TSTRING:
        if (k->u.s) d_str(D, k->u.s->data, (int)k->u.s->len);
        else d_str(D, NULL, 0);
        break;
      default: break;  /* NIL: no payload */
    }
  }
  d_int(D, p->nupvals);
  for (int i = 0; i < p->nupvals; i++) {
    d_u8(D, p->up_instack ? p->up_instack[i] : 0);
    d_int(D, p->up_idx ? p->up_idx[i] : 0);
  }
  d_int(D, p->nprotos);
  for (int i = 0; i < p->nprotos; i++) d_proto(D, p->protos[i]);
}

/* Write proto `p` to `path`.  Returns 0 on success, -1 on I/O error. */
int pfk_dump_file(const Proto *p, const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  DumpState D = { f, 0 };
  d_bytes(&D, PFKC_MAGIC, 4);
  d_u8(&D, PFKC_FORMAT);
  d_u8(&D, (unsigned char)sizeof(int));
  d_u8(&D, (unsigned char)sizeof(double));
  d_u8(&D, (unsigned char)sizeof(Bytecode));
  d_int(&D, 0x01020304);
  d_num(&D, 370.5);
  d_proto(&D, p);
  if (fclose(f) != 0) D.err = 1;
  if (D.err) { remove(path); return -1; }
  return 0;
}

/* ---------------- undump ---------------- */
typedef struct {
  lua_State *L;
  const unsigned char *b;
  size_t n, pos;
  const char *err;
} LoadState;

static int u_bytes(LoadState *S, void *out, size_t n) {
  if (S->err) return 0;
  if (n > S->n - S->pos) { S->err = "truncated bytecode file"; return 0; }
  if (n) memcpy(out, S->b + S->pos, n);
  S->pos += n;
  return 1;
}
static unsigned char ld_u8(LoadState *S) { unsigned char v = 0; u_bytes(S, &v, 1); return v; }
static int ld_int(LoadState *S) { int v = 0; u_bytes(S, &v, sizeof v); return v; }
static double ld_num(LoadState *S) { double v = 0; u_bytes(S, &v, sizeof v); return v; }
static int u_count(LoadState *S, const char *what) {
  int v = ld_int(S);
  if (!S->err && (v < 0 || v > PFKC_MAXN)) { S->err = what; return 0; }
  return S->err ? 0 : v;
}

/* returns malloc'd NUL-terminated copy; *len receives length; NULL on
 * error or for an explicit NULL string (*isnull=1). */
static char *u_str(LoadState *S, int *len, int *isnull) {
  *isnull = 0; *len = 0;
  int l = ld_int(S);
  if (S->err) return NULL;
  if (l == -1) { *isnull = 1; return NULL; }
  if (l < 0 || (size_t)l > S->n - S->pos) { S->err = "bad string length"; return NULL; }
  char *s = (char *)malloc((size_t)l + 1);
  if (!s) { S->err = "out of memory"; return NULL; }
  memcpy(s, S->b + S->pos, (size_t)l);
  s[l] = 0;
  S->pos += (size_t)l;
  *len = l;
  return s;
}

static void free_proto(Proto *p) {
  if (!p) return;
  for (int i = 0; i < p->nprotos; i++) free_proto(p->protos[i]);
  free(p->protos);
  free(p->code);
  free(p->k);
  free(p->up_instack);
  free(p->up_idx);
  free((char *)p->name);
  free(p);
}

static Proto *u_proto(LoadState *S, int depth, int parent_nup_ok) {
  (void)parent_nup_ok;
  if (depth > PFKC_MAXDEPTH) { S->err = "bytecode nesting too deep"; return NULL; }
  Proto *p = (Proto *)calloc(1, sizeof(Proto));
  if (!p) { S->err = "out of memory"; return NULL; }
  int len, isnull;
  char *nm = u_str(S, &len, &isnull);
  p->name = nm ? nm : NULL;
  if (S->err) goto fail;
  p->linedefined = ld_int(S);
  p->numparams = ld_int(S);
  p->is_vararg = ld_int(S);
  if (S->err) goto fail;
  if (p->numparams < 0 || p->numparams > 250) { S->err = "bad parameter count"; goto fail; }

  p->ncode = u_count(S, "bad code size");
  if (S->err) goto fail;
  if (p->ncode == 0) { S->err = "empty function body"; goto fail; }
  if ((size_t)p->ncode > (S->n - S->pos) / sizeof(Bytecode)) { S->err = "truncated bytecode file"; goto fail; }
  p->code = (Bytecode *)malloc(sizeof(Bytecode) * (size_t)p->ncode);
  if (!p->code) { S->err = "out of memory"; goto fail; }
  u_bytes(S, p->code, sizeof(Bytecode) * (size_t)p->ncode);

  p->nconst = u_count(S, "bad constant count");
  if (S->err) goto fail;
  if ((size_t)p->nconst > S->n - S->pos) { S->err = "truncated bytecode file"; goto fail; }
  if (p->nconst) {
    p->k = (Const *)calloc((size_t)p->nconst, sizeof(Const));
    if (!p->k) { S->err = "out of memory"; goto fail; }
  }
  for (int i = 0; i < p->nconst && !S->err; i++) {
    Const *k = &p->k[i];
    k->tag = ld_u8(S);
    switch (k->tag) {
      case LUA_TNIL: break;
      case LUA_TBOOLEAN: k->u.b = ld_int(S) != 0; break;
      case LUA_TNUMBER:  k->u.n = ld_num(S); break;
      case LUA_TSTRING: {
        char *s = u_str(S, &len, &isnull);
        if (S->err) break;
        k->u.s = isnull ? NULL : intern_string(S->L, s, (unsigned)len);
        free(s);
        break;
      }
      default: S->err = "bad constant type"; break;
    }
  }
  if (S->err) goto fail;

  p->nupvals = u_count(S, "bad upvalue count");
  if (S->err) goto fail;
  if (p->nupvals > 255) { S->err = "bad upvalue count"; goto fail; }
  if (p->nupvals) {
    p->up_instack = (unsigned char *)calloc((size_t)p->nupvals, 1);
    p->up_idx = (int *)calloc((size_t)p->nupvals, sizeof(int));
    if (!p->up_instack || !p->up_idx) { S->err = "out of memory"; goto fail; }
  }
  for (int i = 0; i < p->nupvals && !S->err; i++) {
    p->up_instack[i] = ld_u8(S) ? 1 : 0;
    p->up_idx[i] = ld_int(S);
    if (!S->err && (p->up_idx[i] < 0 || p->up_idx[i] > 255)) S->err = "bad upvalue index";
  }
  if (S->err) goto fail;

  p->nprotos = u_count(S, "bad prototype count");
  if (S->err) goto fail;
  if ((size_t)p->nprotos > S->n - S->pos) { S->err = "truncated bytecode file"; goto fail; }
  if (p->nprotos) {
    p->protos = (Proto **)calloc((size_t)p->nprotos, sizeof(Proto *));
    if (!p->protos) { S->err = "out of memory"; goto fail; }
  }
  for (int i = 0; i < p->nprotos; i++) {
    p->protos[i] = u_proto(S, depth + 1, 1);
    if (S->err) goto fail;
  }

  /* validate instructions against the tables we just loaded */
  for (int i = 0; i < p->ncode; i++) {
    Bytecode in = p->code[i];
    int op = OP_GET_OPCODE(in);
    if (op >= OP_NUM) { S->err = "invalid opcode in bytecode"; goto fail; }
    if (op == OP_LOADK && OP_GET_sBx(in) >= p->nconst) { S->err = "constant index out of range"; goto fail; }
    if (op == OP_CLOSURE && OP_GET_sBx(in) >= p->nprotos) { S->err = "prototype index out of range"; goto fail; }
    if (op == OP_GETUP || op == OP_SETUP) {
      if (OP_GET_B(in) >= p->nupvals) { S->err = "upvalue index out of range"; goto fail; }
    }
  }
  if (OP_GET_OPCODE(p->code[p->ncode - 1]) != OP_RETURN &&
      OP_GET_OPCODE(p->code[p->ncode - 1]) != OP_JMP) {
    S->err = "function does not end in return";
    goto fail;
  }
  return p;
fail:
  free_proto(p);
  return NULL;
}

/* Does the buffer start with the PFK bytecode magic? */
int pfk_is_bytecode(const char *buf, size_t len) {
  return len >= 4 && memcmp(buf, PFKC_MAGIC, 4) == 0;
}

/* Load a bytecode image.  Returns a fresh 0-upvalue Lua closure, or
 * NULL with a message copied into errbuf (size errsz). */
T_Closure *pfk_undump(lua_State *L, const char *buf, size_t len,
                      char *errbuf, size_t errsz) {
  LoadState S = { L, (const unsigned char *)buf, len, 0, NULL };
  char magic[4];
  u_bytes(&S, magic, 4);
  if (!S.err && memcmp(magic, PFKC_MAGIC, 4) != 0) S.err = "not a PFK bytecode file";
  if (!S.err && ld_u8(&S) != PFKC_FORMAT) S.err = S.err ? S.err : "bytecode format version mismatch";
  if (!S.err) {
    unsigned char si = ld_u8(&S), sd = ld_u8(&S), sb = ld_u8(&S);
    if (!S.err && (si != sizeof(int) || sd != sizeof(double) || sb != sizeof(Bytecode)))
      S.err = "bytecode built for an incompatible platform";
  }
  if (!S.err && ld_int(&S) != 0x01020304) S.err = S.err ? S.err : "bytecode endianness mismatch";
  if (!S.err && ld_num(&S) != 370.5) S.err = S.err ? S.err : "bytecode number format mismatch";
  Proto *p = S.err ? NULL : u_proto(&S, 0, 0);
  if (!S.err && p && p->nupvals != 0) S.err = "main chunk cannot have upvalues";
  if (!S.err && S.pos != S.n) S.err = "trailing garbage after bytecode";
  if (S.err) {
    if (p) free_proto(p);
    if (errbuf && errsz) snprintf(errbuf, errsz, "%s", S.err);
    return NULL;
  }
  if (!p->name) {
    p->name = strdup("=bytecode");
  }
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  if (!cl) { free_proto(p); if (errbuf && errsz) snprintf(errbuf, errsz, "out of memory"); return NULL; }
  cl->isC = 0;
  cl->u.l.p = p;
  cl->u.l.nup = 0;
  cl->u.l.upval = NULL;
  return cl;
}

/* Like compile_push(): place a loaded chunk at stack[PFK_CSTAGE] so
 * lua_pcall(L,0,0,0) runs it.  On error pushes the message, returns 1. */
int pfk_undump_push(lua_State *L, const char *buf, size_t len, const char *name) {
  char err[200];
  T_Closure *cl = pfk_undump(L, buf, len, err, sizeof err);
  if (!cl) {
    char msg[300];
    (void)name;
    snprintf(msg, sizeof msg, "%s", err);
    snprintf(L->errbuf, sizeof L->errbuf, "%s", msg);
    lua_pushstring(L, msg);
    return 1;
  }
  int need = PFK_CSTAGE + 8;
  if (L->thread.stacksize < need) {
    TValue *ns = (TValue *)realloc(L->thread.stack, sizeof(TValue) * (size_t)need);
    if (!ns) { lua_pushstring(L, "out of memory"); return 1; }
    for (int i = L->thread.stacksize; i < need; i++) setnilvalue(&ns[i]);
    L->thread.stack = ns;
    L->thread.stacksize = need;
  }
  setclvalue(&L->thread.stack[PFK_CSTAGE], cl);
  L->thread.top = PFK_CSTAGE;
  return 0;
}
