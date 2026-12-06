/* lcompile.c — recursive-descent PFK source -> bytecode compiler.
 *
 * Register allocation model (matches the VM in lvm.c):
 *   - Locals of a function live in registers starting at R(0).
 *   - The chunk itself is a function; its locals occupy low registers.
 *   - Each scope owns a contiguous register window [scope_base, ...).
 *   - A fresh temporary register is allocated per expression and freed
 *     when the enclosing scope closes.
 *
 * Operand conventions (32-bit words, see include/lcore.h):
 *   ABC  : op | A<<8 | B<<16 | C<<25          (B,C are 9-bit unsigned)
 *   ABx  : op | A<<8 | sBx<<16                (sBx is 14-bit, bits16-29)
 *
 *   OP_CALL    : ABC(A=fn_reg, B=narg, C=nres)
 *   OP_GETG    : ABx(A=dst_reg, sBx=const_index)
 *   OP_SETG    : ABC(A=const_index, B=0, C=src_reg)   [VM reads k[sBx] & c]
 *   OP_LOADK   : ABx(A=dst_reg, sBx=const_index)
 *   OP_JMP/IF  : ABx(A=reg, sBx=target)      where target = current_idx+1
 *   OP_IFEQ    : ABC(A=reg1,B=reg2,sC=offset) where sC = target - idx - 1
 *
 *  NOTE: sBx / sC sign-extension is done in lvm.c; the compiler stores
 *  absolute target indices (non-negative) which the VM turns into a
 *  relative offset.
 */
#include "lcore.h"
#include "llex.h"
#include "lua.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ================= bytecode buffer ================= */
typedef struct {
  Bytecode *data;
  int size;
  int cap;
  Const *consts;
  int nconsts;
  int constcap;
} CodeGen;

static void cg_init(CodeGen *cg) {
  memset(cg, 0, sizeof(*cg));
  cg->cap = 128;
  cg->data = (Bytecode *)malloc(sizeof(Bytecode) * cg->cap);
  cg->constcap = 32;
  cg->consts = (Const *)malloc(sizeof(Const) * cg->constcap);
}

static void cg_emit(CodeGen *cg, Bytecode inst) {
  if (cg->size >= cg->cap) {
    cg->cap *= 2;
    cg->data = (Bytecode *)realloc(cg->data, sizeof(Bytecode) * cg->cap);
  }
  cg->data[cg->size++] = inst;
}

/* Emit an ABx-form JMP/IF with sBx = target_index - current_position.
 * The compiler stores sBx as a *relative forward/backward* offset that
 * the VM's signext_sbx() will interpret.  Because the VM does
 *   pc = code + signext_sbx(sBx)
 * and at the moment of a JMP the PC has *already* been advanced to
 * (inst+1), the value we must store is  (target - (inst_idx + 1)).
 * For forward targets target > idx+1 so the value is positive and fits
 * in 14-bit unsigned; for backward loops it is negative and we store it
 * in 14-bit two's complement (signext_sbx restores it). */
static int cg_emit_rel(CodeGen *cg, int opc, int a) {
  cg_emit(cg, MAKE_ABx(opc, a, 0));   /* placeholder, sBx patched later */
  return cg->size - 1;
}
static void cg_patch_rel(CodeGen *cg, int idx, int target) {
  int rel = target - (idx + 1);
  unsigned ub = rel & 0x3FFF;          /* 14-bit two's complement */
  int a = OP_GET_A(cg->data[idx]);
  cg->data[idx] = MAKE_ABx(OP_GET_OPCODE(cg->data[idx]), a, (int)ub);
}

/* ABC-form conditional branch with a *small* signed C offset.
 * VM does: pc = code + signext_sc(sC).  At execution PC has advanced
 * past the inst, so store sC = target - (idx+1).  Range -256..255. */
static void cg_emit_ifeq(CodeGen *cg, int ra, int rb, int target) {
  int rel = target - cg->size;        /* will become (idx+1) after emit */
  if (rel < -256) rel = -256;
  if (rel > 255)  rel = 255;
  cg_emit(cg, MAKE_ABC(OP_IFEQ, ra, rb, (unsigned)rel & 0x1FF));
}

/* ================= constants ================= */
static int cg_const(CodeGen *cg, int tag, const Const *u) {
  for (int i = 0; i < cg->nconsts; i++) {
    if (cg->consts[i].tag == tag) {
      if (tag == LUA_TNUMBER  && cg->consts[i].u.n == u->u.n) return i;
      if (tag == LUA_TBOOLEAN && cg->consts[i].u.b == u->u.b) return i;
      if (tag == LUA_TSTRING  && cg->consts[i].u.s == u->u.s) return i;
    }
  }
  if (cg->nconsts >= cg->constcap) {
    cg->constcap *= 2;
    cg->consts = (Const *)realloc(cg->consts, sizeof(Const) * cg->constcap);
  }
  cg->consts[cg->nconsts] = *u;
  return cg->nconsts++;
}
static int cg_const_num(CodeGen *cg, double n){ Const c; c.tag=LUA_TNUMBER; c.u.n=n; return cg_const(cg,LUA_TNUMBER,&c);}
static int cg_const_bool(CodeGen *cg, int b){ Const c; c.tag=LUA_TBOOLEAN; c.u.b=b; return cg_const(cg,LUA_TBOOLEAN,&c);}
static int cg_const_str(CodeGen *cg, T_String *s){ Const c; c.tag=LUA_TSTRING; c.u.s=s; return cg_const(cg,LUA_TSTRING,&c);}

/* ================= scopes / locals ================= */
typedef struct { char *name; int reg; } LocalVar;
typedef struct {
  LocalVar *vars; int n; int cap;
  int nextreg;    /* next free register in this scope */
} Scope;

typedef struct {
  CodeGen cg;
  Lexer lx;
  /* two-slot lookahead ring: buf[0] is the next token, buf[1] the one
     after.  has = how many are pending (0..2). */
  Token buf[2];
  int has;
  Scope *stack; int nscope; int scopecap;
  lua_State *L;
  int nlocals;   /* number of persistent local slots (registers [0..nlocals) */
  int freereg;   /* next free TEMPORARY register; always >= nlocals */
} Compiler;

static Token peek(Compiler *c) {
  if (c->has > 0) return c->buf[0];
  c->buf[0] = lex(&c->lx);
  c->has = 1;
  return c->buf[0];
}
static Token advance(Compiler *c) {
  Token t = peek(c);
  if (c->has > 1) { c->buf[0] = c->buf[1]; c->has--; }
  else c->has = 0;
  return t;
}
/* Look ahead at the token that follows the pending one (2-token peek).
 * Caches it so subsequent peek/advance see the right sequence. */
static Token peek2(Compiler *c) {
  /* Ensure the current token (buf[0]) is present first; peek2 must not
     assume buf[0] is valid when the ring is empty. */
  if (c->has < 1) { c->buf[0] = lex(&c->lx); c->has = 1; }
  if (c->has < 2) { c->buf[1] = lex(&c->lx); c->has = 2; }
  return c->buf[1];
}
static int match_op(Compiler *c, int op) { Token t = peek(c); if (t.kind==T_OP && t.op==op){advance(c);return 1;} return 0; }
static int match(Compiler *c, TokKind kind) { Token t = peek(c); if (t.kind==kind){advance(c);return 1;} return 0; }

static int local_hi(Compiler *c);

/* Fresh TEMPORARY register.  Temporaries and callees live in a disjoint
 * pool strictly ABOVE every local slot: fresh_reg() allocates from
 * max(freereg, local_hi), so an in-flight temp can never reuse a live
 * local's register.  This is what keeps `local x = 5; print(x)` correct:
 * the callee/arg temporaries of print never touch R(x). */
/* Fresh TEMPORARY register.  Temporaries and C-call result/callee slots
 * live strictly ABOVE the persistent local region [0 .. nlocals).  This is
 * what makes `local x = 5; print(x)` correct: a C callee's result written
 * back into its low register can never land in a live local's slot. */
static int fresh_reg(Compiler *c) {
  int r = c->freereg;
  if (r < c->nlocals) r = c->nlocals;
  if (getenv("PFK_TRACE_LOCAL"))
    fprintf(stderr, "    [FRESH] -> reg %d (freereg=%d nlocals=%d)\n", r, c->freereg, c->nlocals);
  c->freereg = r + 1;
  return r;
}

/* Persistent local region size = number of local slots so far.  The top
 * scope owns the persistent window; locals are allocated sequentially in
 * [0 .. nlocals). */
static int local_hi(Compiler *c) {
  (void)c;
  return 0; /* kept for interface; fresh_reg no longer depends on it */
}

/* Persistent local slots are allocated sequentially into the top scope's
 * vars[] and occupy registers [0 .. nlocals).  A scope owns a contiguous
 * window of the persistent region; popping just frees the scope's vars,
 * leaving nlocals/freereg untouched so temporaries never reuse a live
 * local. */
static void push_scope(Compiler *c) {
  if (c->nscope >= c->scopecap) {
    c->scopecap = c->scopecap ? c->scopecap * 2 : 8;
    c->stack = (Scope *)realloc(c->stack, sizeof(Scope) * c->scopecap);
  }
  Scope *s = &c->stack[c->nscope];
  s->nextreg = c->nlocals;
  s->n = 0; s->cap = 4;
  s->vars = (LocalVar *)malloc(sizeof(LocalVar) * s->cap);
  c->nscope++;
}
static void pop_scope(Compiler *c) {
  if (!c->nscope) return;
  c->nscope--;
  /* The persistent region [0..nlocals) and the temp high-water (freereg)
   * are global to the chunk and must NOT be reset: locals declared here
   * are still live at the caller's frame.  Only the scope bookkeeping
   * (n) is released; the next push starts a fresh window. */
  c->stack[c->nscope].n = 0;
}

static int declare_local(Compiler *c, const char *name, int reg) {
  Scope *s = &c->stack[c->nscope - 1];
  if (s->n >= s->cap) {
    s->cap *= 2;
    s->vars = (LocalVar *)realloc(s->vars, sizeof(LocalVar) * s->cap);
  }
  /* Copy the name: callers (the `local` statement) may free their
     temporary name array after returning, so the scope must own its
     own copy or lookups would read freed memory. */
  size_t n = strlen(name);
  char *copy = (char *)malloc(n + 1);
  memcpy(copy, name, n + 1);
  s->vars[s->n].name = copy;
  s->vars[s->n].reg = reg;
  s->n++;
  return reg;
}
static int find_local(Compiler *c, const char *name) {
  for (int i = c->nscope - 1; i >= 0; i--) {
    Scope *s = &c->stack[i];
    for (int j = 0; j < s->n; j++)
      if (!strcmp(s->vars[j].name, name))
        return s->vars[j].reg;
  }
  return -1;
}

typedef struct { int reg; } ExprResult;

static ExprResult parse_expr(Compiler *c);
static ExprResult parse_block(Compiler *c, TokKind until);
static ExprResult parse_table(Compiler *c);
static ExprResult parse_call(Compiler *c, Token fn, int nres);
static ExprResult parse_suffixed_atom(Compiler *c);

/* ================= expressions ================= */
static ExprResult parse_expr(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_suffixed_atom(c);
  Token t = peek(c);

  for (;;) {
    /* comparison (non-associative): == != < > <= >= */
    if (t.kind == T_LEQ || t.kind == T_GEQ ||
        (t.kind == T_OP && (t.op == LOP_LT || t.op == LOP_GT ||
                             t.op == LOP_EQ || t.op == LOP_NEQ))) {
      int opc;
      if (t.kind == T_LEQ) opc = OP_LE;
      else if (t.kind == T_GEQ) opc = OP_GE;
      else opc = (t.op == LOP_EQ) ? OP_EQ : (t.op == LOP_NEQ ? OP_NE
             : (t.op == LOP_LT ? OP_LT : OP_GT));
      advance(c);
      ExprResult right = parse_suffixed_atom(c);
      int reg = fresh_reg(c);
      if (right.reg != reg)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
      cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
      left.reg = reg;
      t = peek(c);
      continue;
    }
    if (t.kind == T_CONCAT) {
      advance(c);
      ExprResult right = parse_suffixed_atom(c);
      int reg = fresh_reg(c);
      if (right.reg != reg)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
      cg_emit(cg, MAKE_ABC(OP_CONCAT, reg, left.reg, reg));
      left.reg = reg;
      t = peek(c);
      continue;
    }
    if (t.kind == T_OP &&
        (t.op == LOP_ADD || t.op == LOP_SUB || t.op == LOP_MUL ||
         t.op == LOP_DIV || t.op == LOP_MOD || t.op == LOP_POW)) {
      int opc;
      switch (t.op) {
        case LOP_ADD: opc = OP_ADD; break;
        case LOP_SUB: opc = OP_SUB; break;
        case LOP_MUL: opc = OP_MUL; break;
        case LOP_DIV: opc = OP_DIV; break;
        case LOP_MOD: opc = OP_MOD; break;
        case LOP_POW: opc = OP_POW; break;
        default: opc = OP_ADD;
      }
      advance(c);
      ExprResult right = parse_suffixed_atom(c);
      int reg = fresh_reg(c);
      if (right.reg != reg)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
      cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
      left.reg = reg;
      t = peek(c);
      continue;
    }
    if (t.kind == T_AND) {
      advance(c);
      ExprResult right = parse_suffixed_atom(c);
      int reg = fresh_reg(c);
      int tmpreg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NOT, tmpreg, left.reg, 0));
      int ifidx = cg_emit_rel(cg, OP_IF, tmpreg);
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
      int false_code = cg->size;
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
      cg_patch_rel(cg, ifidx, false_code);
      left.reg = reg;
      t = peek(c);
      continue;
    }
    if (t.kind == T_OR) {
      advance(c);
      ExprResult right = parse_suffixed_atom(c);
      int reg = fresh_reg(c);
      int tmpreg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NOT, tmpreg, left.reg, 0));
      int ifidx = cg_emit_rel(cg, OP_IF, tmpreg);
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
      int else_code = cg->size;
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
      cg_patch_rel(cg, ifidx, else_code);
      left.reg = reg;
      t = peek(c);
      continue;
    }
    break;
  }
  return left;
}

static ExprResult parse_suffixed_atom(Compiler *c) {
  CodeGen *cg = &c->cg;
  Token t = peek(c);

  switch (t.kind) {
    case T_NUMBER: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_num(cg, t.num);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg};
    }
    case T_TRUE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 1);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg};
    }
    case T_FALSE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 0);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg};
    }
    case T_NIL: {
      advance(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NIL, reg, 1, 0));
      return (ExprResult){reg};
    }
    case T_STRING: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_str(cg, t.str);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg};
    }
    case T_NOT: {
      advance(c);
      ExprResult e = parse_expr(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NOT, reg, e.reg, 0));
      return (ExprResult){reg};
    }
    case T_FUNCTION: {
      advance(c);
      if (match_op(c, LOP_LPAREN)) {
        while (!match_op(c, LOP_RPAREN)) {
          if (peek(c).kind == T_NAME) advance(c);
          else break;
          match_op(c, LOP_COMMA);
        }
      }
      parse_block(c, T_END);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_CLOSURE, reg, 0, 0));
      return (ExprResult){reg};
    }
    default: break;
  }

  if (t.kind == T_OP) {
    if (t.op == LOP_LBRACE) return parse_table(c);
    if (t.op == LOP_LPAREN) {
      advance(c);
      ExprResult e = parse_expr(c);
      match_op(c, LOP_RPAREN);
      return e;
    }
    if (t.op == LOP_SUB) {
      advance(c);
      ExprResult e = parse_expr(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_UNM, reg, e.reg, 0));
      return (ExprResult){reg};
    }
    if (t.op == LOP_LEN) {
      advance(c);
      ExprResult e = parse_expr(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_LEN, reg, e.reg, 0));
      return (ExprResult){reg};
    }
  }

  if (t.kind == T_NAME) {
    Token fn = advance(c);
    Token nx = peek(c);
    if (nx.kind == T_OP && nx.op == LOP_LPAREN)
      return parse_call(c, fn, 1);
    int localreg = find_local(c, fn.name);
    if (localreg >= 0) {
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, localreg, 0));
      return (ExprResult){reg};
    }
    /* global */
    int reg = fresh_reg(c);
    T_String *ns = intern_string(c->L, fn.name, (unsigned int)strlen(fn.name));
    int ci = cg_const_str(cg, ns);
    cg_emit(cg, MAKE_ABx(OP_GETG, reg, ci));
    for (;;) {
      Token s = peek(c);
      if (s.kind == T_OP && s.op == LOP_DOT) {
        advance(c);
        Token fld = advance(c);
        int r = fresh_reg(c);
        int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
        int keyreg = fresh_reg(c);
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
        cg_emit(cg, MAKE_ABC(OP_GETTAB, r, reg, keyreg));
        reg = r;
      } else if (s.kind == T_OP && s.op == LOP_LBRACK) {
        advance(c);
        ExprResult idx = parse_expr(c);
        match_op(c, LOP_RBRACK);
        int r = fresh_reg(c);
        cg_emit(cg, MAKE_ABC(OP_GETTAB, r, reg, idx.reg));
        reg = r;
      } else break;
    }
    return (ExprResult){reg};
  }

  /* unknown: nil */
  advance(c);
  int reg = fresh_reg(c);
  cg_emit(cg, MAKE_ABC(OP_NIL, reg, 1, 0));
  return (ExprResult){reg};
}

/* function call: place fn into reg, args into reg+1..reg+narg, emit CALL.
 * nres is the number of results requested (0 = void/statement, 1 = value).
 * Returns the register holding the (single) result. */
static ExprResult parse_call(Compiler *c, Token fn, int nres) {
  CodeGen *cg = &c->cg;

  /* C-call clobber fix: 1) a callee register is claimed via fresh_reg() so
     it is never a live local slot.  2) argument temporaries are reserved
     BEFORE the callee is loaded by the same high-water rule.  Since
     fresh_reg() allocates from max(freereg, local_hi), the callee and arg
     registers always sit strictly ABOVE every persistent local, so a C
     result copied back into the callee register can never overwrite a local. */
  int reg = fresh_reg(c);
  advance(c); /* consume '(' */
  int argstart = (peek(c).kind == T_OP && peek(c).op == LOP_RPAREN) ? -1 : 0;

  if (fn.kind == T_NAME) {
    int localreg = find_local(c, fn.name);
    if (localreg >= 0)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, localreg, 0));
    else {
      T_String *ns = intern_string(c->L, fn.name, (unsigned int)strlen(fn.name));
      int ci = cg_const_str(cg, ns);
      cg_emit(cg, MAKE_ABx(OP_GETG, reg, ci));
    }
  }

  int narg = 0;
  if (argstart >= 0) {
    do {
      ExprResult a = parse_expr(c);
      int dest = reg + 1 + narg;
      if (a.reg != dest)
        cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
      narg++;
    } while (match_op(c, LOP_COMMA));
  }
  match_op(c, LOP_RPAREN);

  cg_emit(cg, MAKE_ABC(OP_CALL, reg, narg, nres));
  /* A C call (e.g. print, tostring) writes its result into the LOW slots
   * [0..) and the VM does not copy it back into `reg` (which is reused as
   * the fn register).  If we need this call's value, copy it out now while
   * it is still valid, before any subsequent instruction clobbers it. */
  int is_c = (fn.kind == T_NAME && find_local(c, fn.name) < 0);
  if (is_c && nres > 0) {
    int outreg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, outreg, reg, 0));
    return (ExprResult){outreg};
  }
  if (is_c)
    return (ExprResult){0};
  return (ExprResult){reg};
}

static ExprResult parse_table(Compiler *c) {
  CodeGen *cg = &c->cg;
  int reg = fresh_reg(c);
  cg_emit(cg, MAKE_ABC(OP_NEWTABLE, reg, 0, 0));
  advance(c); /* '{' */

  int idx = 1;
  Token t = peek(c);
  while (!(t.kind == T_OP && t.op == LOP_RBRACE) && t.kind != T_EOF) {
    if (peek(c).kind == T_NAME) {
      /* Could be a named field `name = value`.  Consume the name and
         check whether the next token is '='.  If so it's a keyed entry;
         otherwise fall through to positional (the name is just a value
         reference — re-evaluated via a fresh move). */
      Token nm = advance(c);
      int nmlen = (int)strlen(nm.name);
      if (match_op(c, LOP_ASSIGN)) {
        ExprResult v = parse_expr(c);
        int keyreg = fresh_reg(c);
        int kci = cg_const_str(cg, intern_string(c->L, nm.name, (unsigned int)nmlen));
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, kci));
        cg_emit(cg, MAKE_ABC(OP_SETTAB, keyreg, reg, v.reg));
      } else {
        /* positional value that happened to be a name reference */
        int localreg = find_local(c, nm.name);
        int keyreg = fresh_reg(c);
        int vreg = fresh_reg(c);
        if (localreg >= 0)
          cg_emit(cg, MAKE_ABC(OP_MOVE, vreg, localreg, 0));
        else {
          int ci = cg_const_str(cg, intern_string(c->L, nm.name, (unsigned int)nmlen));
          cg_emit(cg, MAKE_ABx(OP_GETG, vreg, ci));
        }
        int ci2 = cg_const_num(cg, (double)idx);
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, ci2));
        cg_emit(cg, MAKE_ABC(OP_SETTAB, keyreg, reg, vreg));
        idx++;
      }
    } else {
      ExprResult e = parse_expr(c);
      int keyreg = fresh_reg(c);
      int ci = cg_const_num(cg, (double)idx);
      cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, ci));
      cg_emit(cg, MAKE_ABC(OP_SETTAB, keyreg, reg, e.reg));
      idx++;
    }
    t = peek(c);
    match_op(c, LOP_COMMA);
  }
  match_op(c, LOP_RBRACE);
  return (ExprResult){reg};
}

static ExprResult parse_block(Compiler *c, TokKind until) {
  CodeGen *cg = &c->cg;
  for (;;) {
    Token t = peek(c);
    if (t.kind == until || t.kind == T_EOF) break;

    if (match(c, T_LOCAL)) {
      int nvars = 0;
      char **names = (char **)malloc(sizeof(char *) * 8);
      Token nm = peek(c);
      while (nm.kind == T_NAME) {
        if (nvars >= 8) { advance(c); break; }
        names[nvars++] = nm.name;
        advance(c);
        if (match_op(c, LOP_COMMA)) {
          nm = peek(c);
        } else {
          break;
        }
      }
      push_scope(c);
      Scope *s = &c->stack[c->nscope-1];
      /* Locals occupy fresh slots starting at the *current* temp
       * high-water mark (c->freereg), then that mark is bumped past
       * them.  Because the pool is advanced BEFORE we evaluate any RHS,
       * a later temp can never be allocated into a live local slot
       * (which is exactly what previously clobbered `local x`). */
      for (int i = 0; i < nvars; i++) {
        /* A local is a PERSISTENT slot in the [0..nlocals) region: it takes
         * the next free persistent register and claims it, so no later
         * temporary (which always lives at >= nlocals) can ever reuse it.
         * This is what keeps `local x = 5; print(x)` correct. */
        int lr = c->nlocals++;
        /* Invariant: leave register slot (nlocals-1) reserved for the value
         * the previous statement just wrote there (a local's slot or its
         * temp).  So the temp pool floor and the next local both start at
         * nlocals+1, never at nlocals.  This guarantees a later local's
         * slot never aliases a still-live value, and that a C-call copyback
         * into a low slot can never land on a local. */
        if (c->freereg < c->nlocals + 1) c->freereg = c->nlocals + 1;
        if (getenv("PFK_TRACE_LOCAL"))
          fprintf(stderr, "  [LOCAL] declare '%s' at reg %d (nlocals now %d)\n",
            names[i], lr, c->nlocals);
        s->nextreg = lr + 1;
        declare_local(c, names[i], lr);
      }
      /* `local a[, b, ...] = expr1[, expr2, ...]`.  Detect the optional
       * '=' with match_op (peek+advance atomically) so the 2-token
       * lookahead ring can never leave '=' cached and confuse the RHS
       * parser.  No-assign form leaves the locals as nil. */
      if (match_op(c, LOP_ASSIGN)) {
        for (int i = 0; i < nvars; i++) {
          if (i > 0) {
            if (!match_op(c, LOP_COMMA)) break;
          }
          ExprResult e = parse_expr(c);
          int lr = s->vars[i].reg;
          if (e.reg != lr)
            cg_emit(cg, MAKE_ABC(OP_MOVE, lr, e.reg, 0));
        }
      } else {
        for (int i = 0; i < nvars; i++)
          cg_emit(cg, MAKE_ABC(OP_NIL, s->vars[i].reg, 1, 0));
      }
      free(names);
    }
    else if (match(c, T_IF)) {
      ExprResult cond = parse_expr(c);
      match(c, T_THEN);
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      parse_block(c, T_ELSE);
      int end_then = cg->size;
      int jmpidx = cg_emit_rel(cg, OP_JMP, 0);
      int has_else = match(c, T_ELSE);
      if (has_else)
        parse_block(c, T_END);
      else
        match(c, T_END);
      int end = cg->size;
      int target = has_else ? end_then : end;
      cg_patch_rel(cg, ifidx, target);
      cg_patch_rel(cg, jmpidx, end);
    }
    else if (match(c, T_WHILE)) {
      int start = cg->size;
      ExprResult cond = parse_expr(c);
      match(c, T_DO);
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      parse_block(c, T_END);
      int end = cg->size;
      int jmpback = cg_emit_rel(cg, OP_JMP, 0);
      cg_patch_rel(cg, ifidx, end);
      cg_patch_rel(cg, jmpback, start);
    }
    else if (match(c, T_REPEAT)) {
      int start = cg->size;
      parse_block(c, T_UNTIL);
      ExprResult cond = parse_expr(c);
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      int jmpback = cg_emit_rel(cg, OP_JMP, 0);
      cg_patch_rel(cg, ifidx, start);
      (void)jmpback;
    }
    else if (match(c, T_FOR)) {
      Token nm = advance(c);
      match_op(c, LOP_ASSIGN);
      ExprResult lo = parse_expr(c);
      match_op(c, LOP_COMMA);
      ExprResult hi = parse_expr(c);
      ExprResult step = (ExprResult){0};
      if (match_op(c, LOP_COMMA))
        step = parse_expr(c);
      match(c, T_DO);
      push_scope(c);
      {
        Scope *fs = &c->stack[c->nscope - 1];
        int reg_i = c->nlocals++;                /* persistent local slot */
        if (c->freereg < c->nlocals + 1) c->freereg = c->nlocals + 1;
        fs->nextreg = reg_i + 1;
        declare_local(c, nm.name, reg_i);
      }
      int reg_i_local = c->stack[c->nscope - 1].vars[0].reg;
      int reg_ctrl = fresh_reg(c);
      int reg_step = fresh_reg(c);

      /* ctrl = lo; i = ctrl; step = step or 1 */
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_ctrl, lo.reg, 0));
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_i_local, reg_ctrl, 0));
      if (step.reg)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_step, step.reg, 0));
      else {
        int ci = cg_const_num(cg, 1.0);
        cg_emit(cg, MAKE_ABx(OP_LOADK, reg_step, ci));
      }

      int start = cg->size;
      parse_block(c, T_END);
      /* ctrl = ctrl + step */
      cg_emit(cg, MAKE_ABC(OP_ADD, reg_ctrl, reg_ctrl, reg_step));
      /* i = ctrl */
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_i_local, reg_ctrl, 0));
      /* if ctrl > hi goto end */
      int tmp = fresh_reg(c);
      int hicp = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_MOVE, hicp, hi.reg, 0));
      cg_emit(cg, MAKE_ABC(OP_GT, tmp, reg_ctrl, hicp));
      int jmpend = cg_emit_rel(cg, OP_IF, tmp);
      int jmpbody = cg_emit_rel(cg, OP_JMP, 0);
      int end = cg->size;
      cg_patch_rel(cg, jmpbody, start);
      cg_patch_rel(cg, jmpend, end);
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_i_local, reg_ctrl, 0));
      pop_scope(c);
    }
    else if (match(c, T_RETURN)) {
      if (peek(c).kind == T_EOF || peek(c).kind == T_END ||
          peek(c).kind == T_ELSE) {
        cg_emit(cg, MAKE_ABC(OP_RETURN, 0, 0, 0));
      } else {
        ExprResult e = parse_expr(c);
        cg_emit(cg, MAKE_ABC(OP_MOVE, 1, e.reg, 0));
        cg_emit(cg, MAKE_ABC(OP_RETURN, 0, 1, 0));
      }
    }
    else if (match(c, T_BREAK)) {
      /* no-op (simplified) */
    }
    else if (match(c, T_FUNCTION)) {
      Token nm = advance(c);
      /* `local function`: first token after `function` is the name;
         otherwise it is a param list `( ... )`. */
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_LPAREN)) {
        Token nm2 = advance(c);
        int reg_fn = c->nlocals++;
        if (c->freereg < c->nlocals + 1) c->freereg = c->nlocals + 1;
        declare_local(c, nm2.name, reg_fn);
      }
      if (match_op(c, LOP_LPAREN)) {
        while (!match_op(c, LOP_RPAREN)) {
          if (peek(c).kind == T_NAME) advance(c);
          else break;
          match_op(c, LOP_COMMA);
        }
      }
      int reg = fresh_reg(c);
      /* store the function in global nm (or local if declared) */
      if (match_op(c, LOP_ASSIGN)) {
        cg_emit(cg, MAKE_ABC(OP_CLOSURE, reg, 0, 0));
        parse_block(c, T_END);
      } else {
        parse_block(c, T_END);
        cg_emit(cg, MAKE_ABC(OP_CLOSURE, reg, 0, 0));
        T_String *ns = intern_string(c->L, nm.name, (unsigned int)strlen(nm.name));
        int ci = cg_const_str(cg, ns);
        cg_emit(cg, MAKE_ABC(OP_SETG, ci, 0, reg));
      }
      (void)reg;
    }
    else {
      /* Statement:
         *  name = expr            → local or global assignment
         *  name.field = expr      → simplified: evaluate RHS, discard
         *  name(...)              → function-call statement
         *  other expression       → evaluate and discard
         */
      Token lhs = peek(c);
      if (lhs.kind == T_NAME) {
        /* Look ahead at the token after the name WITHOUT committing it,
           using the two-token lookahead ring. */
        int lreg = find_local(c, lhs.name);
        Token aft = peek2(c);
        int is_assign = (aft.kind == T_OP && aft.op == LOP_ASSIGN);
        int is_dot    = (aft.kind == T_OP && aft.op == LOP_DOT);
        int is_call   = (aft.kind == T_OP && aft.op == LOP_LPAREN);

        if (is_assign || is_dot) {
          advance(c); /* consume the name */
          if (is_dot) {
            Token fld = advance(c); /* field name */
            advance(c); /* '=' */
            ExprResult v = parse_expr(c);
            (void)fld; (void)v;
          } else {
            advance(c); /* consume '=' */
            ExprResult v = parse_expr(c);
            if (lreg >= 0)
              cg_emit(cg, MAKE_ABC(OP_MOVE, lreg, v.reg, 0));
            else {
              T_String *ns = intern_string(c->L, lhs.name, (unsigned int)strlen(lhs.name));
              int ci = cg_const_str(cg, ns);
              cg_emit(cg, MAKE_ABC(OP_SETG, ci, 0, v.reg));
            }
          }
        } else if (is_call) {
          /* Bare function-call statement: the result is discarded, so
           * request 0 results to avoid the C-call copyback clobbering a
           * live local register.  Emit it directly (not via parse_expr,
           * which would request a value). */
          Token fnTok = advance(c);
          parse_call(c, fnTok, 0);
        } else if (lreg >= 0) {
          /* bare local reference: evaluate as an expression. */
          ExprResult e = parse_expr(c);
          (void)e;
        } else {
          /* bare global reference as a statement — no-op */
          advance(c);
        }
      } else {
        ExprResult e = parse_expr(c);
        (void)e;
      }
    }

    match_op(c, LOP_SEMI);
  }

  cg_emit(cg, MAKE_ABC(OP_RETURN, 0, 0, 0));
  return (ExprResult){0};
}

/* ================= public entry ================= */
static void ensure_stack_size(lua_State *L, int need) {
  if (L->thread.stacksize < need + 4) {
    int newsize = L->thread.stacksize ? L->thread.stacksize * 2 : 128;
    if (newsize < need + 4) newsize = need + 4;
    L->thread.stack = (TValue *)realloc(L->thread.stack, sizeof(TValue) * newsize);
    L->thread.stacksize = newsize;
  }
}

int compile_push(lua_State *L, const char *src, size_t len, const char *name) {
  Compiler comp;
  memset(&comp, 0, sizeof(comp));
  comp.L = L;
  comp.lx.src = src;
  comp.lx.pos = 0;
  comp.lx.line = 1;
  comp.lx.L = L;
  cg_init(&comp.cg);

/* Root chunk scope: the VM runs the chunk with reg_base=0, so the
 * first usable local register is 0.  The closure at stack[0] is NOT in
 * a register slot; registers are absolute [reg_base .. ].  Locals
 * therefore start at R(0). */
  push_scope(&comp);
  comp.stack[comp.nscope-1].nextreg = 0;
  comp.freereg = 0;   /* temp pool starts at 0; fresh_reg keeps it above locals */

  parse_block(&comp, T_EOF);

  if (getenv("PFK_DUMP")) {
    CodeGen *_d = &comp.cg;
    fprintf(stderr, "DUMP nconst=%d ncode=%d\n", _d->nconsts, _d->size);
    for (int _i = 0; _i < _d->size; _i++) {
      unsigned inst = _d->data[_i];
      fprintf(stderr, "  [%2d] op=%3u a=%3u b=%3u c=%3u\n",
        _i, inst & 0xFF, (inst >> 8) & 0xFF, (inst >> 16) & 0x1FF, (inst >> 25) & 0x1FF);
    }
  }

  CodeGen *cg = &comp.cg;
  Proto *p = (Proto *)malloc(sizeof(Proto));
  memset(p, 0, sizeof(*p));
  p->name = name ? name : "=chunk";
  p->code = cg->data;
  p->ncode = cg->size;
  p->k = cg->consts;
  p->nconst = cg->nconsts;

  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 0;
  cl->u.l.p = p;
  cl->u.l.nup = 0;
  cl->u.l.upval = NULL;

  /* Place the chunk closure at base=PFK_CSTAGE so its local registers
   * [PFK_CSTAGE ..] never collide with the C-call staging area [0 .. narg). */
  ensure_stack_size(L, PFK_CSTAGE + 4);
  L->thread.stack[PFK_CSTAGE].tag = LUA_TFUNCTION;
  L->thread.stack[PFK_CSTAGE].u.cl = cl;
  L->thread.top = PFK_CSTAGE;
  return 0;
}
