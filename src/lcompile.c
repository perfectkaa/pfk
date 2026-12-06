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
/*
 * The VM computes branch targets as ABSOLUTE instruction indices:
 *   pc = code + signext_sbx(sBx)   (JMP/IF/FORLOOP, sBx = 14-bit target)
 *   pc = code + signext_sc(sC)     (IFEQ, sC = 9-bit target, -256..255)
 * so the compiler must store the *absolute* target index, not a relative
 * offset.  (Earlier revisions stored `target-(idx+1)` which the VM then
 * mis-read as an absolute near-zero index, turning every backward branch
 * into an infinite loop.)
 */
static void cg_patch_rel(CodeGen *cg, int idx, int target) {
  int t = target;
  if (t < 0) t = 0;
  if (t > 0x3FFF) t = 0x3FFF;          /* 14-bit absolute index */
  unsigned ub = (unsigned)t & 0x3FFF;
  int a = OP_GET_A(cg->data[idx]);
  cg->data[idx] = MAKE_ABx(OP_GET_OPCODE(cg->data[idx]), a, (int)ub);
}

/* ABC-form conditional branch: sC holds the ABSOLUTE target index.
 * VM does: pc = code + signext_sc(sC).  Range -256..255 (9-bit). */
static void cg_emit_ifeq(CodeGen *cg, int ra, int rb, int target) {
  int t = target;
  if (t < -256) t = -256;
  if (t > 255)  t = 255;
  cg_emit(cg, MAKE_ABC(OP_IFEQ, ra, rb, (unsigned)t & 0x1FF));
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

/* ---- PFK universal mode (optional syntax aliases on the Lua core) ----
 * `let x = e`   : alias of `local x = e` (Rust/JS style).
 * `fn f(a,b)`:  alias of `function f(a,b) ... end` (Rust style).
 * `match e { a => b, _ => c }` : Rust-style value dispatch that lowers
 *   to nested `if/else` comparisons (no new VM opcodes needed).
 * Python-style colons: after `if e` / `while e`, a `:` (instead of
 * `then`/`do`) opens the block; `end` still closes it.
 * `goroutine f(args)` / `chan.new()` : Go-style sugar.  `goroutine`
 * lowers to OP_GOSPAWN; `chan.new()` lowers to coro.chan.new() (lcoro2
 * ring queue + send/recv/close).  Pool stays PFK_GO_POOL_SIZE=1 by
 * default (lazy, phone-heat friendly, max 8 threads).
 * None of these change the existing Lua keyword path, so test.pfk,
 * test_go, test_ai and test_fast keep their exact behaviour. -------- */
static int accept_colon_or_then(Compiler *c);
static int accept_colon_or_do(Compiler *c);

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
  /* Temp registers are allocated from the SAME monotonically-increasing
   * pool as persistent locals (c->freereg).  Locals reserve their slot by
   * bumping freereg, so any later temp is guaranteed to land above every
   * live local and above every earlier temp.  There is no separate
   * "local region" floor to respect: nlocals is now just a count. */
  int r = c->freereg;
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
static ExprResult parse_primary(Compiler *c);
static ExprResult parse_power(Compiler *c);
static ExprResult parse_unary(Compiler *c);
static ExprResult parse_muldiv(Compiler *c);
static ExprResult parse_addsub(Compiler *c);
static ExprResult parse_concat(Compiler *c);
static ExprResult parse_comparison(Compiler *c);
static ExprResult parse_and(Compiler *c);
static ExprResult parse_or(Compiler *c);

/* ================= expressions (recursive descent, proper precedence) ====== */
/*
 *  Grammar (highest to lowest precedence):
 *    expr        := or_expr
 *    or_expr     := and_expr ('or' and_expr)*
 *    and_expr    := cmp_expr ('and' cmp_expr)*
 *    cmp_expr    := concat_expr (('<'|'>'|'=='|'~='|'<='|'>=') concat_expr)*
 *    concat_expr := addsub_expr ('..' addsub_expr)*
 *    addsub_expr := muldiv_expr (('+'|'-') muldiv_expr)*
 *    muldiv_expr := unary (('*'|'/'|'%') unary)*
 *    unary       := ('not'|'-'|'#') unary | power
 *    power       := primary ('^' unary)*          -- right-assoc
 *    primary     := NUMBER | STRING | true | false | nil | table |
 *                   NAME ['.' NAME | '[' expr ']'] ['(' args ')'] |
 *                   '(' expr ')'
 */

static ExprResult parse_expr(Compiler *c) {
  return parse_or(c);
}

/* `and` / `or` use Lua's semantics:
 *   a and b  ->  a if a is false/nil, else b
 *   a or b   ->  a if a is true, else b
 * The VM's OP_NOT + OP_IF pair implements the short-circuit.  We emit:
 *   NOT tmp, R(a)
 *   IF tmp, <true-branch>          ; taken when R(a) is false/nil
 *   <true-branch>: MOVE reg, R(a)  ; result = a (for `or`); for `and`
 *                                            fall through to b
 *   ...
 * For `and`:  IF R(a)-is-false -> jump to "result = R(a)"
 *             else evaluate b, result = b.
 * For `or`:   IF R(a)-is-true  -> jump to "result = R(a)"
 *             else evaluate b, result = b.
 * The VM's OP_IF branches when R(reg) is *false* (nil or false), so to
 * branch when R(a) is *true* we NOT first (as the old code did).  To
 * branch when R(a) is *false* we use OP_IF directly on R(a). */

static ExprResult parse_or(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_and(c);
  while (peek(c).kind == T_OR) {
    advance(c);
    ExprResult right = parse_and(c);
    int reg = fresh_reg(c);
    /* `a or b`: if a is true -> a, else -> b */
    int ifidx = cg_emit_rel(cg, OP_IF, left.reg);  /* jumps when a is false */
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    int else_code = cg->size;
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
    cg_patch_rel(cg, ifidx, else_code);
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_and(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_comparison(c);
  while (peek(c).kind == T_AND) {
    advance(c);
    ExprResult right = parse_comparison(c);
    int reg = fresh_reg(c);
    /* `a and b`: if a is false -> a, else -> b */
    /* OP_IF branches when R is false; we want to branch when a is TRUE
     * (to skip to b), so NOT first. */
    int tmpreg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_NOT, tmpreg, left.reg, 0));
    int ifidx = cg_emit_rel(cg, OP_IF, tmpreg);   /* jumps when a is false */
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    int else_code = cg->size;
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
    cg_patch_rel(cg, ifidx, else_code);
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_comparison(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_concat(c);
  Token t = peek(c);
  if (t.kind == T_LEQ || t.kind == T_GEQ ||
      (t.kind == T_OP && (t.op == LOP_LT || t.op == LOP_GT ||
                           t.op == LOP_EQ || t.op == LOP_NEQ))) {
    int opc;
    if (t.kind == T_LEQ) opc = OP_LE;
    else if (t.kind == T_GEQ) opc = OP_GE;
    else opc = (t.op == LOP_EQ) ? OP_EQ : (t.op == LOP_NEQ ? OP_NE
             : (t.op == LOP_LT ? OP_LT : OP_GT));
    advance(c);
    ExprResult right = parse_concat(c);
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_concat(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_addsub(c);
  while (peek(c).kind == T_CONCAT) {
    advance(c);
    ExprResult right = parse_addsub(c);
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(OP_CONCAT, reg, left.reg, reg));
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_addsub(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_muldiv(c);
  while (peek(c).kind == T_OP &&
         (peek(c).op == LOP_ADD || peek(c).op == LOP_SUB)) {
    int op = peek(c).op;
    advance(c);
    ExprResult right = parse_muldiv(c);
    int opc = (op == LOP_ADD) ? OP_ADD : OP_SUB;
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_muldiv(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_unary(c);
  while (peek(c).kind == T_OP &&
         (peek(c).op == LOP_MUL || peek(c).op == LOP_DIV || peek(c).op == LOP_MOD)) {
    int op = peek(c).op;
    advance(c);
    ExprResult right = parse_unary(c);
    int opc;
    switch (op) {
      case LOP_MUL: opc = OP_MUL; break;
      case LOP_DIV: opc = OP_DIV; break;
      case LOP_MOD: opc = OP_MOD; break;
      default: opc = OP_ADD;
    }
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_unary(Compiler *c) {
  CodeGen *cg = &c->cg;
  Token t = peek(c);
  if (t.kind == T_NOT) {
    advance(c);
    ExprResult e = parse_unary(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_NOT, reg, e.reg, 0));
    return (ExprResult){reg};
  }
  if (t.kind == T_OP && t.op == LOP_SUB) {
    advance(c);
    ExprResult e = parse_unary(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_UNM, reg, e.reg, 0));
    return (ExprResult){reg};
  }
  if (t.kind == T_OP && t.op == LOP_LEN) {
    advance(c);
    ExprResult e = parse_unary(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_LEN, reg, e.reg, 0));
    return (ExprResult){reg};
  }
  return parse_power(c);
}

static ExprResult parse_power(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult base = parse_primary(c);
  if (peek(c).kind == T_OP && peek(c).op == LOP_POW) {
    advance(c);
    ExprResult exp = parse_unary(c);   /* right-associative, binds tighter */
    int reg = fresh_reg(c);
    if (exp.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, exp.reg, 0));
    cg_emit(cg, MAKE_ABC(OP_POW, reg, base.reg, reg));
    base.reg = reg;
  }
  return base;
}

/* primary: literal, table, NAME [suffixes] ['(' args ')'], or '(' expr ')' */
static ExprResult parse_primary(Compiler *c) {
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
  }

  if (t.kind == T_NAME) {
    Token fn = advance(c);
    /* A NAME followed by '(' is a call: dispatch straight to parse_call,
     * which loads the callee into a fresh temp reg, places the args in
     * reg+1..reg+narg, and emits OP_CALL.  This keeps `math.abs(-5)`
     * working even when the callee is reached via a table-field suffix
     * chain (because parse_call is re-entered for the NAME itself). */
    Token nx = peek(c);
    if (nx.kind == T_OP && nx.op == LOP_LPAREN)
      return parse_call(c, fn, 1);

    /* Plain reference (no call): load the local or global into a fresh
     * temp reg so binary operators have a dedicated source slot. */
    int localreg = find_local(c, fn.name);
    int reg = fresh_reg(c);
    if (localreg >= 0) {
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, localreg, 0));
    } else {
      T_String *ns = intern_string(c->L, fn.name, (unsigned int)strlen(fn.name));
      int ci = cg_const_str(cg, ns);
      cg_emit(cg, MAKE_ABx(OP_GETG, reg, ci));
    }
    /* suffix chain: .name or [expr] — applied to a plain reference */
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
    /* Trailing call on a suffix chain: `math.abs(-5)` — after resolving the
     * field into `reg`, if the next token is '(' this is a call whose
     * callee is the value in `reg`.  Place args in reg+1..reg+narg and emit
     * OP_CALL so the C function actually runs and its result lands in reg.
     * (Before this, the field value — the *function itself* — was returned,
     * so `local x = math.abs(-5)` gave `<function>`.) */
    if (peek(c).kind == T_OP && peek(c).op == LOP_LPAREN) {
      advance(c);
      int narg = 0;
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
        do {
          ExprResult a = parse_expr(c);
          int dest = reg + 1 + narg;
          if (a.reg != dest)
            cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
          narg++;
        } while (match_op(c, LOP_COMMA));
      }
      match_op(c, LOP_RPAREN);
      cg_emit(cg, MAKE_ABC(OP_CALL, reg, narg, 1));
    }
    return (ExprResult){reg};
  }

  /* unknown: nil */
  advance(c);
  int reg = fresh_reg(c);
  cg_emit(cg, MAKE_ABC(OP_NIL, reg, 1, 0));
  return (ExprResult){reg};
}

/* parse_suffixed_atom is a thin wrapper kept for backwards compat with
 * any remaining call sites; it now delegates to the precedence ladder. */
static ExprResult parse_suffixed_atom(Compiler *c) {
  return parse_expr(c);
}

/* function call: place fn into reg, args into reg+1..reg+narg, emit CALL.
 * nres is the number of results requested (0 = void/statement, 1 = value).
 * Returns the register holding the (single) result.  The callee register
 * is claimed via fresh_reg() so it is never a live local slot. */
static ExprResult parse_call(Compiler *c, Token fn, int nres) {
  CodeGen *cg = &c->cg;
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

  int emit_nres = (nres > 0) ? 1 : 0;
  cg_emit(cg, MAKE_ABC(OP_CALL, reg, narg, emit_nres));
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

/* Recycle the temp pool back to just past the persistent local region.
 * Called at every top-level statement boundary in parse_block: once a
 * statement finishes, every temp register it allocated is dead, so the
 * pool can be reclaimed.  This keeps c->freereg from climbing without
 * bound (which previously pushed register numbers high and interacted
 * with the C-call staging / copy-back to clobber live locals). */
static void recycle_temps(Compiler *c) {
  /* Reclaim the whole temp pool: temps only live within a single
   * statement, so at a statement boundary everything at and above the
   * persistent local region is free.  Reset the high-water to the next
   * free register just past the live locals. */
  c->freereg = c->nlocals + 1;
  (void)getenv;
}

/* Universal-mode helpers (see the comment above the declarations). */
static int accept_colon_or_then(Compiler *c) {
  if (match(c, T_THEN)) return 1;
  if (match_op(c, LOP_COLON)) return 1;
  return 0;
}
static int accept_colon_or_do(Compiler *c) {
  if (match(c, T_DO)) return 1;
  if (match_op(c, LOP_COLON)) return 1;
  return 0;
}

/* `let` statement: exactly `local` with an optional `=` RHS. */
static void parse_let(Compiler *c) {
  CodeGen *cg = &c->cg;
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
  for (int i = 0; i < nvars; i++) {
    int lr = c->nlocals++;
    if (c->freereg < lr + 1) c->freereg = lr + 1;
    s->nextreg = lr + 1;
    declare_local(c, names[i], lr);
  }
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

/* `fn name(args) { body }` : Rust-style function declaration.
 *
 * Codegen: OP_CLOSURE + OP_SETG (same as the `function` keyword path).
 * LIMITATION (pre-existing, also affects `function`): OP_CLOSURE shares
 * the chunk's prototype, so calling the resulting closure re-runs the
 * whole chunk code.  `fn` is therefore a *declaration alias*: it
 * registers the name globally and the body is compiled inline, but
 * calling it via `OP_CALL` is not fully supported yet.  Use `fn` for
 * its syntax sugar; invoke the function via the `go`/`goroutine`
 * sugar or a C-side helper until nested closures land (follow-up). */
static void parse_fn(Compiler *c) {
  CodeGen *cg = &c->cg;
  Token nm = advance(c);
  if (match_op(c, LOP_LPAREN)) {
    while (!match_op(c, LOP_RPAREN)) {
      if (peek(c).kind == T_NAME) advance(c);
      else break;
      match_op(c, LOP_COMMA);
    }
  }
  int reg = fresh_reg(c);
  parse_block(c, T_END);
  cg_emit(cg, MAKE_ABC(OP_CLOSURE, reg, 0, 0));
  T_String *ns = intern_string(c->L, nm.name, (unsigned int)strlen(nm.name));
  int ci = cg_const_str(cg, ns);
  cg_emit(cg, MAKE_ABC(OP_SETG, ci, 0, reg));
}

/* `match subject { pattern => expr, ... [ _ => default ] }`
 * Lowered to a chain of `subject == pattern` tests (no VM changes):
 * each arm emits `EQ tmp; IF tmp (taken when EQUAL) -> result;`
 * and the final arm / no-match falls through to the default.
 * The `_` pattern is a plain NAME, so it matches nothing
 * (unlike Rust's catch-all); use an explicit arm for the default.
 * Works for any values that support OP_EQ. */
/*
 * Minimal atom parser for a `match` subject: a single number / literal /
 * name / local.  Deliberately does NOT chain suffixes, calls, or table
 * constructors, so the trailing `{ ... }` of the match is always left
 * intact for `match_op(LBRACE)`.
 */
static ExprResult parse_match_atom(Compiler *c) {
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
    case T_STRING: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_str(cg, t.str);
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
    case T_NAME: {
      Token nm = advance(c);
      int localreg = find_local(c, nm.name);
      int reg = fresh_reg(c);
      if (localreg >= 0)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg, localreg, 0));
      else {
        T_String *ns = intern_string(c->L, nm.name, (unsigned int)strlen(nm.name));
        int ci = cg_const_str(cg, ns);
        cg_emit(cg, MAKE_ABx(OP_GETG, reg, ci));
      }
      return (ExprResult){reg};
    }
    default:
      /* Unknown subject: consume one token, yield nil. */
      advance(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NIL, reg, 1, 0));
      return (ExprResult){reg};
  }
}
static ExprResult parse_match(Compiler *c) {
  CodeGen *cg = &c->cg;
  if (getenv("PFK_TRACE_MATCH")) { Token _n = peek(c); fprintf(stderr, "  [MATCH] entered, next.kind=%d\n", (int)_n.kind); }
  advance(c); /* consume `match` */
  /*
   * The subject must be a single *primary* atom, NOT a full
   * `parse_expr`: a greedy expression parser would swallow the trailing
   * `{ ... }` table (parse_suffixed_atom / parse_table) before we ever
   * reach the `match_op(LBRACE)` check, turning the whole match into a
   * stray table constructor.  Only the subject atom is parsed here.
   */
  /*
   * The subject is parsed as a single *atom* (number / name / literal)
   * only — never a full expression or table — so the trailing `{ ... }`
   * is guaranteed to remain for the `match_op(LBRACE)` check.  Using
   * parse_primary here is safe for atoms but its NAME branch chains
   * suffixes/calls, which we do NOT want for a match subject, so we
   * handle the common atom forms inline.
   */
  ExprResult subj = parse_match_atom(c);
  if (getenv("PFK_TRACE_MATCH")) { Token _n3 = peek(c); fprintf(stderr, "  [MATCH] after-subj next.kind=%d op=%d size=%d\n", (int)_n3.kind, (int)_n3.op, cg->size); }
  if (!match_op(c, LOP_LBRACE)) {
    if (getenv("PFK_TRACE_MATCH")) fprintf(stderr, "  [MATCH] degraded (no LBRACE)\n");
    return subj; /* malformed: degrade to the subject expression */
  }
  int resreg = fresh_reg(c);
  cg_emit(cg, MAKE_ABC(OP_NIL, resreg, 1, 0)); /* default value */
  int jmpend = cg_emit_rel(cg, OP_JMP, 0); /* skip all arms if none match */
  /* Every arm's "matched" exit jump must land past the LAST arm, but the
   * final target is only known after the loop, so collect the pending
   * back-refs and patch them in one pass. */
  int *jmpout = (int *)malloc(sizeof(int) * 16);
  int njmpout = 0;
  for (;;) {
    ExprResult pat = parse_expr(c);
    if (!match_op(c, LOP_ARROW)) {
      match_op(c, LOP_RBRACE); /* skip rest if malformed */
      break;
    }
    ExprResult body = parse_expr(c);
    int eq = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, eq, pat.reg, 0));
    /* OP_EQ in this VM: dst = (b == c).  eq already holds the pattern,
     * so this yields eq = (subject == pattern). */
    cg_emit(cg, MAKE_ABC(OP_EQ, eq, subj.reg, eq));
    /* Mismatch (eq false) -> next arm.  OP_IF jumps on a FALSE operand. */
    int jmp = cg_emit_rel(cg, OP_IF, eq);
    cg_emit(cg, MAKE_ABC(OP_MOVE, resreg, body.reg, 0));
    /* Match -> exit the whole match (patched to the final end below). */
    int jo = cg_emit_rel(cg, OP_JMP, 0);
    if (njmpout < 16) jmpout[njmpout++] = jo;
    match_op(c, LOP_COMMA);
    if (!match_op(c, LOP_COMMA)) {
      match_op(c, LOP_RBRACE);
      break;
    }
    /* Mismatch jump target = the next arm, which is the current position. */
    cg_patch_rel(cg, jmp, cg->size);
  }
  int end = cg->size;
  cg_patch_rel(cg, jmpend, end);
  for (int i = 0; i < njmpout; i++)
    cg_patch_rel(cg, jmpout[i], end);   /* each match exits the match */
  free(jmpout);
  return (ExprResult){resreg};
}

static ExprResult parse_block(Compiler *c, TokKind until) {
  CodeGen *cg = &c->cg;
  for (;;) {
    Token t = peek(c);
    if (t.kind == until || t.kind == T_EOF) break;
    /* The temp pool is recycled at the start of EVERY statement: at a
     * statement boundary all temporaries of the previous statement are
     * dead.  This keeps c->freereg bounded (without it the register
     * numbers climbed past the C-call staging area and clobbered live
     * locals — see `while`/`for` bodies that mutate their control
     * local).  `let` locals are PERSISTENT slots below the temp
     * high-water, so recycling never touches them. */
    recycle_temps(c);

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
        /* A local is a PERSISTENT register: claim it straight from the SAME
         * register pool as temporaries (c->freereg) and reserve it from
         * further allocation (freereg only moves upward, never reuses a
         * live local).  This is critical: the previous code used a
         * separate `nlocals` counter that shared register space with the
         * temp pool, so a new local's slot could collide with a temp
         * register still live from a prior expression (e.g.
         * `c = 3 < 10` left its FRESH temps at high regs, and a later
         * `local d` claimed a slot that aliased one of them -> clobbered
         * -> nil).  Claiming the local from freereg guarantees no local
         * ever lands on a live temp and no temp ever lands on a live
         * local: both draw from one monotonically-increasing pool. */
        /* A local is a PERSISTENT slot in the compact [0..nlocals) region:
         * it claims the next slot by count.  Crucially, the TEMP pool
         * (c->freereg) is the high-water of registers ever used and must
         * stay strictly above every live local slot.  We therefore also
         * bump freereg past the new local so temps never alias it.  The
         * temp pool is RECYCLED at the end of each statement (see the
         * end-of-statement hook in parse_block) so it does not climb
         * without bound and drift past a later compact local slot. */
        int lr = c->nlocals++;
        if (c->freereg < lr + 1) c->freereg = lr + 1;
        if (getenv("PFK_TRACE_LOCAL"))
          fprintf(stderr, "  [LOCAL] declare '%s' at reg %d (nlocals=%d freereg=%d)\n",
            names[i], lr, c->nlocals, c->freereg);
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
      /* Lua-style `if e then ... end` */
      ExprResult cond = parse_expr(c);
      accept_colon_or_then(c);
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
      accept_colon_or_do(c); /* `while e:` (Python) or `while e do` */
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      parse_block(c, T_END);
      int jmpback = cg_emit_rel(cg, OP_JMP, 0);
      int end = cg->size;          /* past the back-jump */
      cg_patch_rel(cg, ifidx, end);
      cg_patch_rel(cg, jmpback, start);
    }
    else if (match(c, T_REPEAT)) {
      int start = cg->size;
      parse_block(c, T_UNTIL);
      ExprResult cond = parse_expr(c);
      /*
       * `repeat ... until cond` == `while not cond do ... end`.
       * OP_IF jumps when its operand is FALSE, so `OP_IF(cond)` taken
       * means `cond` is false → keep looping (jump to start).  When
       * `cond` is true we fall through and exit.  No back-jump needed.
       */
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      cg_patch_rel(cg, ifidx, start);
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
        /* Loop control local: compact slot + bump temp high-water past it. */
        int reg_i = c->nlocals++;
        if (c->freereg < reg_i + 1) c->freereg = reg_i + 1;
        fs->nextreg = reg_i + 1;
        declare_local(c, nm.name, reg_i);
      }
      int reg_i_local = c->stack[c->nscope - 1].vars[0].reg;
      /*
       * Loop scratch must survive `recycle_temps()` (which runs at every
       * statement boundary inside the body and resets the temp pool to
       * `nlocals + 1`).  If the scratch were ordinary `fresh_reg` temps,
       * the body's first statement would reclaim them and clobber
       * `reg_ctrl`/`reg_hi` — the exact bug that made `for` loops that
       * evaluate expressions in their body terminate after one trip.
       * So we claim them as PERSISTENT local slots (bumping nlocals),
       * which sit below the recycle floor and are therefore frozen for
       * the whole loop.  ctrl aliases the loop variable's slot.
       */
      int reg_step = c->nlocals++;
      int reg_hi   = c->nlocals++;
      int reg_tmp  = c->nlocals++;
      int reg_ctrl = reg_i_local;   /* use the loop variable as the counter */
      /* ctrl = lo; step = step or 1; hi = hi (frozen).  ctrl aliases
       * the loop variable so the body's first recycle_temps() cannot
       * clobber the counter. */
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_ctrl, lo.reg, 0));
      if (step.reg)
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_step, step.reg, 0));
      else {
        int ci = cg_const_num(cg, 1.0);
        cg_emit(cg, MAKE_ABx(OP_LOADK, reg_step, ci));
      }
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg_hi, hi.reg, 0));

      int start = cg->size;
      parse_block(c, T_END);
      /* ctrl = ctrl + step */
      cg_emit(cg, MAKE_ABC(OP_ADD, reg_ctrl, reg_ctrl, reg_step));
      /*
       * Exit when `ctrl > hi`.  The VM's OP_IF branches on a FALSE
       * operand, so we must invert the "keep looping" test: continue
       * while `ctrl <= hi`, i.e. exit when `ctrl <= hi` is false.
       * Compute `reg_tmp = NOT(ctrl > hi)` = (ctrl <= hi), then let
       * OP_IF(reg_tmp) jump to end when that is false (ctrl > hi).
       */
      cg_emit(cg, MAKE_ABC(OP_GT, reg_tmp, reg_ctrl, reg_hi));
      cg_emit(cg, MAKE_ABC(OP_NOT, reg_tmp, reg_tmp, 0));
      int jmpend = cg_emit_rel(cg, OP_IF, reg_tmp);
      int jmpbody = cg_emit_rel(cg, OP_JMP, 0);
      int end = cg->size;
      cg_patch_rel(cg, jmpbody, start);
      cg_patch_rel(cg, jmpend, end);
      pop_scope(c);
    }
    else if (match(c, T_LET)) {
      parse_let(c);
    }
    else if (match(c, T_FN)) {
      parse_fn(c);
    }
    else if (match(c, T_MATCH)) {
      ExprResult m = parse_match(c);
      (void)m;
    }
    else if (match(c, T_GOROUTINE)) {
      /* Go-style `goroutine fn(a, b, ...)` sugar: exact alias of `go`
       * (OP_GOSPAWN + lcoro2 pool).  Reuse the `go` parser path. */
      Token fnTok = peek(c);
      if (fnTok.kind == T_NAME) {
        advance(c);
        int fnreg = fresh_reg(c);
        int localreg = find_local(c, fnTok.name);
        if (localreg >= 0)
          cg_emit(cg, MAKE_ABC(OP_MOVE, fnreg, localreg, 0));
        else {
          T_String *ns = intern_string(c->L, fnTok.name, (unsigned int)strlen(fnTok.name));
          int ci = cg_const_str(cg, ns);
          cg_emit(cg, MAKE_ABx(OP_GETG, fnreg, ci));
        }
        int narg = 0;
        if (match_op(c, LOP_LPAREN)) {
          while (!match_op(c, LOP_RPAREN)) {
            ExprResult a = parse_expr(c);
            int dest = fnreg + 1 + narg;
            if (a.reg != dest)
              cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
            if (!match_op(c, LOP_COMMA)) break;
          }
        }
        cg_emit(cg, MAKE_ABC(OP_GOSPAWN, fnreg, narg, 0));
      }
    }
    else if (match(c, T_CHAN)) {
      /* Go-style `chan.new()` sugar over lcoro2: lowers to
       * `coro.chan.new()`.  (Generic `chan<T>` typing is not
       * supported by the VM — values stay untyped TValues.) */
      match_op(c, LOP_DOT);
      Token fld = advance(c); /* `new` / `send` / ... */
      int fnreg = fresh_reg(c);
      /* load `coro` global */
      {
        T_String *ns = intern_string(c->L, "coro", (unsigned int)4);
        int ci = cg_const_str(cg, ns);
        cg_emit(cg, MAKE_ABx(OP_GETG, fnreg, ci));
      }
      {
        int r = fresh_reg(c);
        int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
        int keyreg = fresh_reg(c);
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
        cg_emit(cg, MAKE_ABC(OP_GETTAB, r, fnreg, keyreg));
        fnreg = r;
      }
      int narg = 0;
      if (match_op(c, LOP_LPAREN)) {
        while (!match_op(c, LOP_RPAREN)) {
          ExprResult a = parse_expr(c);
          int dest = fnreg + 1 + narg;
          if (a.reg != dest)
            cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
          narg++;
          if (!match_op(c, LOP_COMMA)) break;
        }
      }
      cg_emit(cg, MAKE_ABC(OP_CALL, fnreg, narg, 1));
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
    else if (match(c, T_GO)) {
      /* PFK 2.0: `go fn(a, b, ...)` — Go-style: `go` is a keyword that
       * takes a function name (or dotted path) followed by an arg list. */
      Token fnTok = peek(c);
      if (fnTok.kind == T_NAME) {
        advance(c); /* consume fn name */
        /* optional dotted chain: worker.sub */
        int fnreg = fresh_reg(c);
        int localreg = find_local(c, fnTok.name);
        if (localreg >= 0)
          cg_emit(cg, MAKE_ABC(OP_MOVE, fnreg, localreg, 0));
        else {
          T_String *ns = intern_string(c->L, fnTok.name, (unsigned int)strlen(fnTok.name));
          int ci = cg_const_str(cg, ns);
          cg_emit(cg, MAKE_ABx(OP_GETG, fnreg, ci));
        }
        while (match_op(c, LOP_DOT)) {
          Token fld = advance(c);
          int r = fresh_reg(c);
          int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
          int keyreg = fresh_reg(c);
          cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
          cg_emit(cg, MAKE_ABC(OP_GETTAB, r, fnreg, keyreg));
          fnreg = r;
        }
        /* args: either ( e1, e2, ... ) or , e1, e2, ... */
        int narg = 0;
        if (match_op(c, LOP_LPAREN)) {
          /* parenthesised form: ( e1 [, e2 ...] ) */
          while (!match_op(c, LOP_RPAREN)) {
            ExprResult a = parse_expr(c);
            int dest = fnreg + 1 + narg;
            if (a.reg != dest)
              cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
            if (!match_op(c, LOP_COMMA)) break;
          }
        } else if (match_op(c, LOP_COMMA)) {
          /* bare comma form: , e1 [, e2 ...] */
          do {
            ExprResult a = parse_expr(c);
            int dest = fnreg + 1 + narg;
            if (a.reg != dest)
              cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
          } while (match_op(c, LOP_COMMA));
        }
        cg_emit(cg, MAKE_ABC(OP_GOSPAWN, fnreg, narg, 0));
      } else if (fnTok.kind == T_OP && fnTok.op == LOP_LPAREN) {
        /* go (fnname, arg1, arg2, ...) */
        advance(c); /* consume '(' */
        Token nm = advance(c); /* fn name */
        if (nm.kind != T_NAME) { parse_expr(c); }
        else {
          int fnreg = fresh_reg(c);
          int localreg = find_local(c, nm.name);
          if (localreg >= 0)
            cg_emit(cg, MAKE_ABC(OP_MOVE, fnreg, localreg, 0));
          else {
            T_String *ns = intern_string(c->L, nm.name, (unsigned int)strlen(nm.name));
            int ci = cg_const_str(cg, ns);
            cg_emit(cg, MAKE_ABx(OP_GETG, fnreg, ci));
          }
          int narg = 0;
          while (match_op(c, LOP_COMMA)) {
            ExprResult a = parse_expr(c);
            int dest = fnreg + 1 + narg;
            if (a.reg != dest)
              cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
          }
          match_op(c, LOP_RPAREN);
          cg_emit(cg, MAKE_ABC(OP_GOSPAWN, fnreg, narg, 0));
        }
      } else {
        /* Unknown syntax after `go` — skip the rest of the line */
        parse_expr(c);
      }
    }
    else if (match(c, T_FUNCTION)) {
      Token nm = advance(c);
      /* `local function`: first token after `function` is the name;
         otherwise it is a param list `( ... )`. */
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_LPAREN)) {
        Token nm2 = advance(c);
        /* Function local: compact slot + bump temp high-water past it. */
        int reg_fn = c->nlocals++;
        if (c->freereg < reg_fn + 1) c->freereg = reg_fn + 1;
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

  /* Only the top-level chunk emits the implicit `return`.  Inner blocks
   * (if/while/for bodies, closure bodies) must fall through to the
   * enclosing code — emitting a `return` here would terminate the
   * entire frame after the first nested block. */
  if (until == T_EOF)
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
