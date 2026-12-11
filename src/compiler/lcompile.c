/* lcompile.c — recursive-descent PFK source -> bytecode compiler.
 *
 * Register allocation model (matches the VM in lvm.c):
 *   - The top-level chunk runs with reg_base = PFK_CSTAGE (see
 *     include/lcore.h) so its persistent locals live at
 *     [PFK_CSTAGE .. PFK_CSTAGE+n) and can never collide with the
 *     C-call staging region [0 .. top).
 *   - Persistent local slots are allocated sequentially from a
 *     monotonic pool; each scope owns a contiguous window of that
 *     region.  Scopes never reclaim registers — reclaiming a live
 *     local's register is exactly what caused the historical
 *     "clobbered local" bugs.
 *   - Temporaries (expression results, call args/results) are drawn
 *     from the SAME monotonic pool (c->freereg) and are recycled at
 *     every top-level statement boundary by recycle_temps(), which
 *     resets the high-water to just past the live local region.  This
 *     keeps register numbers bounded without ever aliasing a live
 *     local.
 *
 * Operand conventions (32-bit words, see include/lcore.h):
 *   ABC  : op | A<<8 | B<<16 | C<<25          (B,C are 9-bit unsigned)
 *   ABx  : op | A<<8 | sBx<<16                (sBx is 14-bit, bits16-29)
 *
 *   OP_CALL    : ABC(A=fn_reg, B=narg, C=nres)
 *   OP_GETG    : ABx(A=dst_reg, sBx=const_index)
 *   OP_SETG    : ABC(A=const_index, B=0, C=src_reg)   [VM reads k[sBx] & c]
 *   OP_LOADK   : ABx(A=dst_reg, sBx=const_index)
 *   OP_JMP/IF  : ABx(A=reg, sBx=ABSOLUTE target)
 *   OP_IFEQ    : ABC(A=reg1,B=reg2,sC=ABSOLUTE target)
 *
 *  NOTE: branch targets are stored as ABSOLUTE instruction indices.
 *  The VM sign-extends sBx / sC (lvm.c) to interpret them; the
 *  compiler clamps targets into the representable range (14-bit for
 *  sBx, 9-bit two's-complement for sC) so out-of-range branches
 *  degrade to a forward jump to 0 rather than mis-branching.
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

/* Emit an ABx-form JMP/IF with sBx = 0 as a placeholder; the real
 * ABSOLUTE target index is patched in later by cg_patch_rel() once the
 * branch site is known.  The VM computes pc = code + signext_sbx(sBx),
 * so the patched value must be the absolute instruction index of the
 * target (clamped to the 14-bit range). */
static int cg_emit_rel(CodeGen *cg, int opc, int a) {
  cg_emit(cg, MAKE_ABx(opc, a, 0));   /* placeholder, sBx patched later */
  return cg->size - 1;
}
static void cg_patch_rel(CodeGen *cg, int idx, int target) {
  int t = target;
  if (idx < 0 || idx >= cg->size) return;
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

typedef struct Compiler {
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
  int stop2;     /* extra block terminator (-1 = none); see parse_block_multi */
  int stop3;
  /* break support: pending JMP indices for the innermost loops */
  int *brk; int nbrk; int brkcap;
  int loopdepth;
  int loopbrk[64];   /* nbrk at loop entry, per depth */
  /* ---- per-function state (one Compiler "frame" per function) ----
   * While a nested function body is compiled, the enclosing function's
   * whole state is snapshotted into `outer` and this struct is reset;
   * name resolution walks the `outer` chain to find upvalues. */
  struct Compiler *outer;
  Proto **protos; int nprotos; int protocap;   /* nested prototypes */
  char **upnames; unsigned char *upinst; int *upidx; int nup; int upcap;
  int numparams;
  int implicit_self;   /* next function body gets a leading `self` param */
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
 * These sugar forms layer on top of the existing Lua keyword path; the
 * Lua path is untouched so the asserted test suite keeps working.
 *
 *   `let x = e`         alias of `local x = e` (Rust/JS style)
 *   `fn f(a, b) .. end` alias of `function f(a, b) .. end` (Rust style).
 *                        LIMITATION: `fn` lowers to a GLOBAL name
 *                        (OP_CLOSURE + OP_SETG) because the shared
 *                        chunk-prototype closure model cannot yet
 *                        represent local closures.  Keep `fn` at the
 *                        END of a chunk - its inline `return` would
 *                        otherwise terminate the whole chunk.
 *   `match e { a => stmt, b => stmt }`
 *                        Rust-style value dispatch, lowered to a
 *                        nested if/else-eq chain (no new VM opcodes).
 *   Python colons:       `if e:` / `while e:` open a block the way
 *                        `then` / `do` do; `end` still closes it.
 *   `goroutine f(..)`    Go-style sugar for OP_GOSPAWN (same path as
 *                        the global `go` keyword).
 *   `chan.new()`        Go-style sugar for `coro.chan.new()` (lcoro2
 *                        ring queue + send/recv/close).  The worker
 *                        pool is created lazily, defaults to 1 OS
 *                        thread (phone-heat safe), capped at 8 via
 *                        PFK_GO_POOL_SIZE.  Thread-safety rules are in
 *                        docs/SYNTAX.md -> "Goroutine / channel
 *                        pattern".  ------------------------------------------------ */
static int accept_colon_or_then(Compiler *c);
static int accept_colon_or_do(Compiler *c);

static int local_hi(Compiler *c);

/* Fresh TEMPORARY register.
 *
 * Temps are allocated from the SAME monotonically-increasing pool as
 * persistent locals (c->freereg).  Locals reserve a slot by bumping
 * freereg, so any later temp is guaranteed to land above every live
 * local AND above every earlier temp.  There is no separate "local
 * region" floor to respect: nlocals is just a count now.
 *
 * This is what makes `local x = 5; print(x)` correct: a C callee's
 * result written back into its low register can never land in x's
 * slot, because x's slot was reserved earlier in the same pool. */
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

/* No-op kept for interface compatibility: fresh_reg() no longer depends
 * on a separate local-region high-water mark. */
static int local_hi(Compiler *c) { (void)c; return 0; }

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
  if (!name) return -1;
  for (int i = c->nscope - 1; i >= 0; i--) {
    Scope *s = &c->stack[i];
    /* newest declaration wins (shadowing) */
    for (int j = s->n - 1; j >= 0; j--)
      if (!strcmp(s->vars[j].name, name))
        return s->vars[j].reg;
  }
  return -1;
}

/* ---------------- upvalue resolution ----------------
 * A name that is not a local of the current function but IS a local
 * (or upvalue) of an enclosing function becomes an upvalue.  Descriptor
 * semantics match the VM's OP_CLOSURE: instack=1 captures the enclosing
 * frame's register idx, instack=0 re-uses the enclosing closure's
 * upvalue idx. */
static int add_upval(Compiler *fs, const char *name, int instack, int idx) {
  if (fs->nup >= fs->upcap) {
    fs->upcap = fs->upcap ? fs->upcap * 2 : 8;
    fs->upnames = (char **)realloc(fs->upnames, sizeof(char *) * fs->upcap);
    fs->upinst = (unsigned char *)realloc(fs->upinst, fs->upcap);
    fs->upidx = (int *)realloc(fs->upidx, sizeof(int) * fs->upcap);
  }
  size_t n = strlen(name);
  char *copy = (char *)malloc(n + 1);
  memcpy(copy, name, n + 1);
  fs->upnames[fs->nup] = copy;
  fs->upinst[fs->nup] = (unsigned char)instack;
  fs->upidx[fs->nup] = idx;
  return fs->nup++;
}
static int resolve_upval(Compiler *fs, const char *name) {
  if (!name) return -1;
  for (int i = 0; i < fs->nup; i++)
    if (!strcmp(fs->upnames[i], name)) return i;
  if (!fs->outer) return -1;
  int r = find_local(fs->outer, name);
  if (r >= 0) return add_upval(fs, name, 1, r);
  int u = resolve_upval(fs->outer, name);
  if (u >= 0) return add_upval(fs, name, 0, u);
  return -1;
}
/* Load variable `name` (local / upvalue / global) into register dst. */
static void emit_load_name(Compiler *c, const char *name, int dst) {
  int lr = find_local(c, name);
  if (lr >= 0) {
    if (lr != dst) cg_emit(&c->cg, MAKE_ABC(OP_MOVE, dst, lr, 0));
    return;
  }
  int u = resolve_upval(c, name);
  if (u >= 0) { cg_emit(&c->cg, MAKE_ABC(OP_GETUP, dst, u, 0)); return; }
  T_String *ns = intern_string(c->L, name ? name : "", name ? (unsigned int)strlen(name) : 0);
  cg_emit(&c->cg, MAKE_ABx(OP_GETG, dst, cg_const_str(&c->cg, ns)));
}
/* Store register src into variable `name` (local / upvalue / global). */
static void emit_store_name(Compiler *c, const char *name, int src) {
  int lr = find_local(c, name);
  if (lr >= 0) {
    if (lr != src) cg_emit(&c->cg, MAKE_ABC(OP_MOVE, lr, src, 0));
    return;
  }
  int u = resolve_upval(c, name);
  if (u >= 0) { cg_emit(&c->cg, MAKE_ABC(OP_SETUP, src, u, 0)); return; }
  T_String *ns = intern_string(c->L, name ? name : "", name ? (unsigned int)strlen(name) : 0);
  cg_emit(&c->cg, MAKE_ABC(OP_SETG, cg_const_str(&c->cg, ns), 0, src));
}

/* callpc1: (index of the OP_CALL that produced this value) + 1, or 0.
 * Lets multi-assignment widen a trailing call to several results. */
/* `(ExprResult){reg, 0}` literals intentionally zero the fold fields. */
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
typedef struct {
  int reg; int callpc1;
  /* BRRR constant folding: set when this value is a numeric literal
   * whose OP_LOADK sits at code index kpc (kpc+1 so 0 = "not const"). */
  int kpc1; double kval;
} ExprResult;

/* Fold `l op r` when both are numeric literals whose LOADKs are the two
 * most recent instructions (nothing else can reference them: they are
 * fresh temps with no jump target between).  Returns 1 and fills *out. */
static int kfold_ok(CodeGen *cg, ExprResult e, int want_pc) {
  /* Guard against stale kpc1 when a wrapper (and/or/parens) moved the
   * value elsewhere: the LOADK must be exactly where we expect AND
   * still target e.reg. */
  if (!e.kpc1 || e.kpc1 - 1 != want_pc || want_pc < 0) return 0;
  Bytecode i = cg->data[want_pc];
  return OP_GET_OPCODE(i) == OP_LOADK && OP_GET_A(i) == e.reg;
}
static int kfold(CodeGen *cg, int *freereg, ExprResult l, ExprResult r,
                 int opc, ExprResult *out) {
  if (!kfold_ok(cg, l, cg->size - 2) || !kfold_ok(cg, r, cg->size - 1))
    return 0;
  double a = l.kval, b = r.kval, v;
  switch (opc) {
    case OP_ADD: v = a + b; break;
    case OP_SUB: v = a - b; break;
    case OP_MUL: v = a * b; break;
    case OP_DIV: if (b == 0) return 0; v = a / b; break;
    case OP_MOD: {
      if (b == 0) return 0;
      v = fmod(a, b);
      if (v != 0 && ((v < 0) != (b < 0))) v += b;
      break;
    }
    case OP_POW: v = (b == 2.0) ? a * a : pow(a, b); break;
    default: return 0;
  }
  if (!isfinite(v)) return 0;
  cg->size -= 2;                       /* drop both LOADKs */
  int reg = l.reg;                     /* reuse left's (lower) temp */
  *freereg = reg + 1 > *freereg ? reg + 1 : *freereg;
  int pc = cg->size;
  cg_emit(cg, MAKE_ABx(OP_LOADK, reg, cg_const_num(cg, v)));
  out->reg = reg; out->callpc1 = 0; out->kpc1 = pc + 1; out->kval = v;
  return 1;
}

/* Re-encode an OP_CALL to request `nres` results. */
static void patch_call_nres(CodeGen *cg, int pc, int nres) {
  Bytecode i = cg->data[pc];
  cg->data[pc] = MAKE_ABC(OP_GET_OPCODE(i), OP_GET_A(i), OP_GET_B(i), nres);
}

static ExprResult parse_expr(Compiler *c);
static ExprResult parse_block(Compiler *c, TokKind until);
static ExprResult parse_table(Compiler *c);
static ExprResult parse_call(Compiler *c, Token fn, int nres);
static ExprResult parse_suffixed_atom(Compiler *c);
static ExprResult parse_primary(Compiler *c);
static ExprResult parse_match(Compiler *c);
static int parse_function_expr(Compiler *c);
static int parse_function_expr_lambda(Compiler *c);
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

/* BUGFIX: the old codegen emitted the right operand BEFORE the branch
 * and then fell through into `MOVE reg, left`, so `a or b` / `a and b`
 * always produced `a` and never short-circuited.  Correct shape:
 *
 *   a or b:   reg = a
 *             NOT t, reg ; IF t -> END      (t false  <=> a truthy)
 *             <code for b> ; reg = b
 *   END:
 *
 *   a and b:  reg = a
 *             IF reg -> END                 (jumps when a is falsy)
 *             <code for b> ; reg = b
 *   END:
 */
static ExprResult parse_or(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_and(c);
  while (peek(c).kind == T_OR) {
    advance(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
    int t = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_NOT, t, reg, 0));
    int jend = cg_emit_rel(cg, OP_IF, t);       /* a truthy -> skip b */
    ExprResult right = parse_and(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_patch_rel(cg, jend, cg->size);
    left.reg = reg;
  }
  return left;
}

static ExprResult parse_and(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult left = parse_comparison(c);
  while (peek(c).kind == T_AND) {
    advance(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, left.reg, 0));
    int jend = cg_emit_rel(cg, OP_IF, reg);     /* a falsy -> result a */
    ExprResult right = parse_comparison(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_patch_rel(cg, jend, cg->size);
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
    if (kfold(cg, &c->freereg, left, right, opc, &left)) continue;
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
    left.reg = reg; left.kpc1 = 0;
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
    /* BUGFIX/FEATURE: `a // b` floor division.  The lexer yields two
     * `/` tokens, so `7 // 2` parsed as `7 / (/2)` → 0.  Compute
     * floor(a/b) as (a - a%b) / b using existing opcodes (OP_MOD is
     * Lua floored modulo, so this equals floor division exactly for
     * finite operands). */
    if (op == LOP_DIV && peek(c).kind == T_OP && peek(c).op == LOP_DIV) {
      advance(c);
      ExprResult right = parse_unary(c);
      int rb = fresh_reg(c);
      if (right.reg != rb) cg_emit(cg, MAKE_ABC(OP_MOVE, rb, right.reg, 0));
      int ra = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_MOVE, ra, left.reg, 0));
      int rm = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_MOD, rm, ra, rb));
      cg_emit(cg, MAKE_ABC(OP_SUB, rm, ra, rm));
      cg_emit(cg, MAKE_ABC(OP_DIV, rm, rm, rb));
      left.reg = rm;
      left.callpc1 = 0; left.kpc1 = 0;
      continue;
    }
    ExprResult right = parse_unary(c);
    int opc;
    switch (op) {
      case LOP_MUL: opc = OP_MUL; break;
      case LOP_DIV: opc = OP_DIV; break;
      case LOP_MOD: opc = OP_MOD; break;
      default: opc = OP_ADD;
    }
    if (kfold(cg, &c->freereg, left, right, opc, &left)) continue;
    int reg = fresh_reg(c);
    if (right.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, right.reg, 0));
    cg_emit(cg, MAKE_ABC(opc, reg, left.reg, reg));
    left.reg = reg; left.kpc1 = 0;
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
    return (ExprResult){reg, 0};
  }
  if (t.kind == T_OP && t.op == LOP_SUB) {
    advance(c);
    ExprResult e = parse_unary(c);
    /* BRRR: fold `-<literal>` into a single LOADK. */
    if (kfold_ok(cg, e, cg->size - 1)) {
      double v = -e.kval;
      cg->data[cg->size - 1] = MAKE_ABx(OP_LOADK, e.reg, cg_const_num(cg, v));
      return (ExprResult){e.reg, 0, e.kpc1, v};
    }
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_UNM, reg, e.reg, 0));
    return (ExprResult){reg, 0};
  }
  if (t.kind == T_OP && t.op == LOP_LEN) {
    advance(c);
    ExprResult e = parse_unary(c);
    int reg = fresh_reg(c);
    cg_emit(cg, MAKE_ABC(OP_LEN, reg, e.reg, 0));
    return (ExprResult){reg, 0};
  }
  return parse_power(c);
}

static ExprResult parse_power(Compiler *c) {
  CodeGen *cg = &c->cg;
  ExprResult base = parse_primary(c);
  if (peek(c).kind == T_OP && peek(c).op == LOP_POW) {
    advance(c);
    ExprResult exp = parse_unary(c);   /* right-associative, binds tighter */
    if (kfold(cg, &c->freereg, base, exp, OP_POW, &base)) return base;
    int reg = fresh_reg(c);
    if (exp.reg != reg)
      cg_emit(cg, MAKE_ABC(OP_MOVE, reg, exp.reg, 0));
    cg_emit(cg, MAKE_ABC(OP_POW, reg, base.reg, reg));
    base.reg = reg; base.kpc1 = 0;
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
      int pc = cg->size;
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0, pc + 1, t.num};
    }
    case T_TRUE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 1);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_FALSE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 0);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_NIL: {
      advance(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NIL, reg, 0, 0));
      return (ExprResult){reg, 0};
    }
    case T_STRING: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_str(cg, t.str);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_MATCH: {
      /* Expression form: `local x = match v { 1 => a, _ => b }`.
       * parse_match expects the keyword already consumed. */
      advance(c);
      return parse_match(c);
    }
    case T_FUNCTION: {
      advance(c);
      int reg = parse_function_expr(c);
      return (ExprResult){reg, 0};
    }
    case T_FN: {
      /* BRRR sugar: `fn(a,b) => a+b` / `fn(a) -> a*2` lambda. */
      advance(c);
      int reg = parse_function_expr_lambda(c);
      return (ExprResult){reg, 0};
    }
    default: break;
  }

  if (t.kind == T_OP) {
    if (t.op == LOP_LBRACE) return parse_table(c);
    if (t.op == LOP_LPAREN) {
      advance(c);
      ExprResult e = parse_expr(c);
      match_op(c, LOP_RPAREN);
      /* `(expr):method(args)` — e.g. ("abc"):upper() */
      if (peek(c).kind == T_OP && peek(c).op == LOP_COLON &&
          peek2(c).kind == T_NAME) {
        advance(c);
        Token fld = advance(c);
        int objreg = e.reg;
        int mreg = fresh_reg(c);
        int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
        int keyreg = fresh_reg(c);
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
        cg_emit(cg, MAKE_ABC(OP_GETTAB, mreg, objreg, keyreg));
        cg_emit(cg, MAKE_ABC(OP_MOVE, mreg + 1, objreg, 0));
        fresh_reg(c);
        advance(c); /* '(' */
        int narg = 1;
        if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
          do {
            ExprResult a = parse_expr(c);
            int dest = mreg + 1 + narg;
            if (a.reg != dest) cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
          } while (match_op(c, LOP_COMMA));
        }
        match_op(c, LOP_RPAREN);
        int pc = cg->size;
        cg_emit(cg, MAKE_ABC(OP_CALL, mreg, narg, 1));
        return (ExprResult){mreg, pc + 1};
      }
      e.callpc1 = 0;  /* (f()) truncates to one value, like Lua */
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
    if (nx.kind == T_OP && nx.op == LOP_COLON) {
      /* `self:method()` — object is a name.  Handle here; the suffix
       * loop below would need it loaded into a temp anyway. */
      advance(c);
      Token fld = advance(c);
      int objreg = fresh_reg(c);
      emit_load_name(c, fn.name, objreg);
      int mreg = fresh_reg(c);
      int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
      int keyreg = fresh_reg(c);
      cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
      cg_emit(cg, MAKE_ABC(OP_GETTAB, mreg, objreg, keyreg));
      if (objreg != mreg + 1) cg_emit(cg, MAKE_ABC(OP_MOVE, mreg + 1, objreg, 0));
      advance(c); /* consume '(' */
      int narg = 1;
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
        do {
          ExprResult a = parse_expr(c);
          int dest = mreg + 1 + narg;
          if (a.reg != dest) cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
          narg++;
        } while (match_op(c, LOP_COMMA));
      }
      match_op(c, LOP_RPAREN);
      int pc = cg->size;
      cg_emit(cg, MAKE_ABC(OP_CALL, mreg, narg, 1));
      return (ExprResult){mreg, pc + 1};
    }

    /* Plain reference (no call): load the local or global into a fresh
     * temp reg so binary operators have a dedicated source slot. */
    int reg = fresh_reg(c);
    emit_load_name(c, fn.name, reg);
    /* suffix chain: .name / [expr] / :name(args) — applied to a plain
     * reference.  BUGFIX: method calls `obj:m()` never parsed: the
     * colon was rejected by accept_colon_or_then in enclosing parsers
     * (e.g. `if` consumed it as a separator), so `o:get()` became
     * `o` (then `get()` looked up a nil global).  Now: obj:m(args)
     * == OP_GETTAB(obj,"m") with obj as hidden argument 1. */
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
      } else if (s.kind == T_OP && s.op == LOP_COLON) {
        advance(c);
        Token fld = advance(c);
        int mreg = fresh_reg(c);
        int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
        int keyreg = fresh_reg(c);
        cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
        cg_emit(cg, MAKE_ABC(OP_GETTAB, mreg, reg, keyreg));
        /* self goes to mreg+1 */
        if (reg != mreg + 1) cg_emit(cg, MAKE_ABC(OP_MOVE, mreg + 1, reg, 0));
        advance(c); /* consume '(' */
        int narg = 1;
        if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
          do {
            ExprResult a = parse_expr(c);
            int dest = mreg + 1 + narg;
            if (a.reg != dest) cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
            narg++;
          } while (match_op(c, LOP_COMMA));
        }
        match_op(c, LOP_RPAREN);
        int pc = cg->size;
        cg_emit(cg, MAKE_ABC(OP_CALL, mreg, narg, 1));
        return (ExprResult){mreg, pc + 1};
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
      int pc = cg->size;
      cg_emit(cg, MAKE_ABC(OP_CALL, reg, narg, 1));
      ExprResult rr = {reg, pc + 1};
      return rr;
    }
    return (ExprResult){reg, 0};
  }

  /* unknown: nil */
  advance(c);
  int reg = fresh_reg(c);
  cg_emit(cg, MAKE_ABC(OP_NIL, reg, 0, 0));
  return (ExprResult){reg, 0};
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
    emit_load_name(c, fn.name, reg);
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

  int emit_nres = (nres > 0) ? nres : 0;
  int pc = cg->size;
  cg_emit(cg, MAKE_ABC(OP_CALL, reg, narg, emit_nres));
  /* callpc1 lets a multi-assignment widen this call (see parse_list) */
  ExprResult r = {reg, pc + 1};
  /* FEATURE: suffixes on a call result: f(x):m(), f(x).field, f(x)[k] */
  for (;;) {
    Token s = peek(c);
    if (s.kind != T_OP) break;
    if (s.op == LOP_DOT && peek2(c).kind == T_NAME) {
      if (r.callpc1) patch_call_nres(cg, r.callpc1 - 1, 1);
      advance(c);
      Token fld = advance(c);
      int nr = fresh_reg(c);
      int keyreg = fresh_reg(c);
      cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg,
              cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)))));
      cg_emit(cg, MAKE_ABC(OP_GETTAB, nr, r.reg, keyreg));
      r = (ExprResult){nr, 0};
    } else if (s.op == LOP_LBRACK) {
      if (r.callpc1) patch_call_nres(cg, r.callpc1 - 1, 1);
      advance(c);
      ExprResult idx = parse_expr(c);
      match_op(c, LOP_RBRACK);
      int nr = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_GETTAB, nr, r.reg, idx.reg));
      r = (ExprResult){nr, 0};
    } else if (s.op == LOP_COLON && peek2(c).kind == T_NAME) {
      if (r.callpc1) patch_call_nres(cg, r.callpc1 - 1, 1);
      advance(c);
      Token fld = advance(c);
      int objreg = r.reg;
      int mreg = fresh_reg(c);
      int keyreg = fresh_reg(c);
      cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg,
              cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)))));
      cg_emit(cg, MAKE_ABC(OP_GETTAB, mreg, objreg, keyreg));
      cg_emit(cg, MAKE_ABC(OP_MOVE, mreg + 1, objreg, 0));
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_LPAREN)) { r = (ExprResult){mreg, 0}; break; }
      advance(c);
      int na = 1;
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
        do {
          ExprResult a = parse_expr(c);
          int dest = mreg + 1 + na;
          if (a.reg != dest) cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
          na++;
        } while (match_op(c, LOP_COMMA));
      }
      match_op(c, LOP_RPAREN);
      int pc2 = cg->size;
      cg_emit(cg, MAKE_ABC(OP_CALL, mreg, na, 1));
      r = (ExprResult){mreg, pc2 + 1};
    } else break;
  }
  return r;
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
        int keyreg = fresh_reg(c);
        int vreg = fresh_reg(c);
        emit_load_name(c, nm.name, vreg);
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
  return (ExprResult){reg, 0};
}

/* Recycle the temp pool back to just past the persistent local region.
 *
 * Called at the start of every top-level statement in parse_block: once
 * the previous statement finishes, every temp register it allocated is
 * dead, so the high-water can be reclaimed.  This keeps c->freereg from
 * climbing without bound (which previously pushed register numbers into
 * the C-call staging area and clobbered live locals via the copy-back).
 *
 * NOTE: this reset only reclaims TEMP registers.  Persistent local
 * slots (below the recycle floor) are never touched, so a local declared
 * inside a loop body keeps its register across iterations. */
static void recycle_temps(Compiler *c) {
  c->freereg = c->nlocals + 1;
}

/* ---------------- function compilation ----------------
 * Compiles ONE function body into its own Proto.  The enclosing
 * Compiler is snapshotted and restored around the body so register /
 * scope state never leak across functions.  The body itself is emitted
 * into a FRESH CodeGen; the caller emits JMP-over-body + OP_CLOSURE.
 * Parameters are bound as locals at R(1..numparams) (R(0)=callee). */
static Proto *compile_function_body(Compiler *c, const char *name) {
  Compiler inner;
  memset(&inner, 0, sizeof(inner));
  inner.L = c->L;
  inner.lx = c->lx;
  inner.buf[0] = c->buf[0];
  inner.buf[1] = c->buf[1];
  inner.has = c->has;
  /* Names not local to the body resolve through the enclosing compiler
   * (which is NOT otherwise touched while the body is parsed; upvalue
   * descriptors added to it by resolve_upval are exactly what we want). */
  inner.outer = c;
  cg_init(&inner.cg);
  inner.stop2 = -1;
  inner.stop3 = -1;
  /* R(0) = callee placeholder; locals start at 1 (R(0) is NOT a local). */
  inner.nlocals = 1;
  push_scope(&inner);
  inner.stack[inner.nscope - 1].nextreg = 1;
  inner.freereg = 1;   /* temps start above R(0) */
  /* `function obj:m(...)` — implicit first parameter `self` */
  if (c->implicit_self) {
    c->implicit_self = 0;
    int r = inner.nlocals++;
    if (inner.freereg < r + 1) inner.freereg = r + 1;
    inner.stack[inner.nscope - 1].nextreg = r + 1;
    declare_local(&inner, "self", r);
    inner.numparams++;
  }
  /* parameter list */
  if (match_op(&inner, LOP_LPAREN)) {
    while (!match_op(&inner, LOP_RPAREN)) {
      Token p = peek(&inner);
      if (p.kind != T_NAME) break;
      advance(&inner);
      int r = inner.nlocals++;
      if (inner.freereg < r + 1) inner.freereg = r + 1;
      inner.stack[inner.nscope - 1].nextreg = r + 1;
      declare_local(&inner, p.name, r);
      inner.numparams++;
      match_op(&inner, LOP_COMMA);
    }
  }
  parse_block(&inner, T_END);
  match(&inner, T_END);   /* consume the closing `end` */
  /* implicit return 0 */
  cg_emit(&inner.cg, MAKE_ABC(OP_RETURN, 0, 0, 0));
  /* build the prototype */
  Proto *proto = (Proto *)calloc(1, sizeof(Proto));
  proto->name = name ? name : "";
  proto->code = inner.cg.data;
  proto->ncode = inner.cg.size;
  proto->k = inner.cg.consts;
  proto->nconst = inner.cg.nconsts;
  proto->numparams = inner.numparams;
  proto->protos = inner.protos;
  proto->nprotos = inner.nprotos;
  proto->nupvals = inner.nup;
  proto->up_instack = inner.upinst;
  proto->up_idx = inner.upidx;
  /* restore the enclosing compiler, advancing its lexer/lookahead */
  c->lx = inner.lx;
  c->buf[0] = inner.buf[0];
  c->buf[1] = inner.buf[1];
  c->has = inner.has;
  return proto;
}

static int parse_function_expr(Compiler *c);

/* Register a nested prototype in the CURRENT function; returns its
 * OP_CLOSURE index. */
static int add_proto(Compiler *c, Proto *p) {
  if (c->nprotos >= c->protocap) {
    c->protocap = c->protocap ? c->protocap * 2 : 8;
    c->protos = (Proto **)realloc(c->protos, sizeof(Proto *) * c->protocap);
  }
  c->protos[c->nprotos] = p;
  return c->nprotos++;
}

/* Compile a function expression body (the `function` keyword has just
 * been consumed, the parameter list may follow).  Emits:
 *   JMP end
 *   <body>                 (in the child's CodeGen)
 *   end: OP_CLOSURE dst, childproto
 * and returns the register. */
static int parse_function_expr(Compiler *c) {
  CodeGen *cg = &c->cg;
  /* The body lives in its own Proto/CodeGen, so nothing is emitted
   * inline here except the OP_CLOSURE. */
  Proto *child = compile_function_body(c, "");
  int idx = add_proto(c, child);
  int reg = fresh_reg(c);
  /* OP_CLOSURE is ABx: bit 16.. selects the nested prototype */
  cg_emit(cg, MAKE_ABx(OP_CLOSURE, reg, idx));
  return reg;
}
/* BRRR: `fn (params) => expr` / `fn (params) -> expr` lambda.
 * Already past the `fn` keyword. */
static int parse_function_expr_lambda(Compiler *c) {
  CodeGen *cg = &c->cg;
  char *params[32]; int nparams=0;
  if (match_op(c, LOP_LPAREN)) {
    while (!match_op(c, LOP_RPAREN)) {
      Token pk = peek(c);
      if (pk.kind != T_NAME || !pk.name) break;
      advance(c);
      if (nparams<32) params[nparams++] = pk.name;
      if (!match_op(c, LOP_COMMA)) break;
    }
    match_op(c, LOP_RPAREN);
  } else if (peek(c).kind == T_NAME) {
    Token pk = peek(c); advance(c);
    if (nparams<32) params[nparams++] = pk.name;
  }
  if (!match_op(c, LOP_ARROW) && !match_op(c, LOP_ARRR)) {
    /* not a lambda arrow: fall back to normal fn body */
    return parse_function_expr(c);
  }
  Compiler inner;
  memset(&inner,0,sizeof(inner));
  inner.L=c->L; inner.lx=c->lx;
  inner.buf[0]=c->buf[0]; inner.buf[1]=c->buf[1]; inner.has=c->has;
  inner.outer=c;
  cg_init(&inner.cg);
  inner.stop2=-1; inner.stop3=-1;
  inner.nlocals=1;
  push_scope(&inner);
  inner.stack[inner.nscope-1].nextreg=1;
  inner.freereg=1;
  for(int i=0;i<nparams;i++){
    int r=inner.nlocals++;
    if(inner.freereg<r+1) inner.freereg=r+1;
    inner.stack[inner.nscope-1].nextreg=r+1;
    declare_local(&inner, params[i], r);
    inner.numparams++;
  }
  ExprResult e = parse_expr(&inner);
  cg_emit(&inner.cg, MAKE_ABC(OP_RETURN, e.reg, 1, 0));
  Proto *child = (Proto *)calloc(1,sizeof(Proto));
  child->name = "<lambda>";
  child->code = inner.cg.data;
  child->ncode = inner.cg.size;
  child->k = inner.cg.consts;
  child->nconst = inner.cg.nconsts;
  child->numparams = inner.numparams;
  child->protos = inner.protos;
  child->nprotos = inner.nprotos;
  child->nupvals = inner.nup;
  child->up_instack = inner.upinst;
  child->up_idx = inner.upidx;
  int idx = add_proto(c, child);
  int reg = fresh_reg(c);
  cg_emit(cg, MAKE_ABx(OP_CLOSURE, reg, idx));
  c->lx=inner.lx; c->buf[0]=inner.buf[0]; c->buf[1]=inner.buf[1]; c->has=inner.has;
  return reg;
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
      cg_emit(cg, MAKE_ABC(OP_NIL, s->vars[i].reg, 0, 0));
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
/* `fn name(args) ... end` — same as `function name(...)`: stores into an
 * existing local/upvalue of that name if one is visible, else a global. */
static int parse_function_expr(Compiler *c);
static void parse_fn(Compiler *c) {
  Token nm = advance(c);
  if (nm.kind != T_NAME || !nm.name) return;
  int reg = parse_function_expr(c);
  emit_store_name(c, nm.name, reg);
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
      return (ExprResult){reg, 0};
    }
    case T_STRING: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_str(cg, t.str);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_TRUE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 1);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_FALSE: {
      advance(c);
      int reg = fresh_reg(c);
      int ci = cg_const_bool(cg, 0);
      cg_emit(cg, MAKE_ABx(OP_LOADK, reg, ci));
      return (ExprResult){reg, 0};
    }
    case T_NIL: {
      advance(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NIL, reg, 0, 0));
      return (ExprResult){reg, 0};
    }
    case T_NAME: {
      Token nm = advance(c);
      int reg = fresh_reg(c);
      emit_load_name(c, nm.name, reg);
      return (ExprResult){reg, 0};
    }
    default:
      /* Unknown subject: consume one token, yield nil. */
      advance(c);
      int reg = fresh_reg(c);
      cg_emit(cg, MAKE_ABC(OP_NIL, reg, 0, 0));
      return (ExprResult){reg, 0};
  }
}
static ExprResult parse_match(Compiler *c) {
  CodeGen *cg = &c->cg;
  if (getenv("PFK_TRACE_MATCH")) { Token _n = peek(c); fprintf(stderr, "  [MATCH] entered, next.kind=%d\n", (int)_n.kind); }
  /* NOTE: the `match` keyword was ALREADY consumed by the caller
   * (`match(c, T_MATCH)` in parse_block).  The old extra advance(c)
   * swallowed the subject, so the subject parser ate the `{` and the
   * whole construct degraded into "evaluate every arm body". */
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
  cg_emit(cg, MAKE_ABC(OP_NIL, resreg, 0, 0)); /* default value */
  /* BUGFIX: previously each arm's BODY was compiled before its equality
   * test, so every arm body executed unconditionally (all arms printed),
   * and a leading unconditional jump plus a 16-entry exit-jump cap made
   * longer matches mis-branch.  Now, per arm:
   *     <pattern>; eq = (subj == pat); IF !eq -> next arm
   *     <body>;    res = body;         JMP -> end
   * `_` is a catch-all default arm. */
  int *jmpout = NULL;
  int njmpout = 0, capout = 0;
  for (;;) {
    if (match_op(c, LOP_RBRACE)) break;          /* `}` (also handles trailing comma) */
    if (peek(c).kind == T_EOF) break;
    int is_default = 0;
    Token pt = peek(c);
    if (pt.kind == T_NAME && pt.name && strcmp(pt.name, "_") == 0) {
      advance(c);
      is_default = 1;
    }
    int jmp = -1;
    if (!is_default) {
      ExprResult pat = parse_expr(c);
      int eq = fresh_reg(c);
      /* OP_EQ: dst = (B == C). */
      cg_emit(cg, MAKE_ABC(OP_EQ, eq, subj.reg, pat.reg));
      /* OP_IF jumps when its operand is FALSE -> skip to next arm. */
      jmp = cg_emit_rel(cg, OP_IF, eq);
    }
    if (!match_op(c, LOP_ARROW)) {
      if (jmp >= 0) cg_patch_rel(cg, jmp, cg->size);
      match_op(c, LOP_RBRACE); /* malformed: stop */
      break;
    }
    ExprResult body = parse_expr(c);
    cg_emit(cg, MAKE_ABC(OP_MOVE, resreg, body.reg, 0));
    if (njmpout >= capout) {
      capout = capout ? capout * 2 : 8;
      jmpout = (int *)realloc(jmpout, sizeof(int) * capout);
    }
    jmpout[njmpout++] = cg_emit_rel(cg, OP_JMP, 0);
    if (jmp >= 0) cg_patch_rel(cg, jmp, cg->size); /* mismatch -> next arm */
    if (!match_op(c, LOP_COMMA)) {
      match_op(c, LOP_RBRACE);
      break;
    }
  }
  int end = cg->size;
  for (int i = 0; i < njmpout; i++)
    cg_patch_rel(cg, jmpout[i], end);   /* each matched arm exits the match */
  free(jmpout);
  return (ExprResult){resreg, 0};
}

/* A block variant that stops at ANY of three delimiters.  The old
 * single-token parse_block(c, T_ELSE) swallowed `end` (and everything
 * after it) into the then-branch of `if cond then ... else ... end`
 * statements without an else at the same nesting level. */
static ExprResult parse_block(Compiler *c, TokKind until);

/* ---- loop / break bookkeeping ---- */
static void loop_enter(Compiler *c) {
  if (c->loopdepth < 64) c->loopbrk[c->loopdepth] = c->nbrk;
  c->loopdepth++;
}
static void loop_leave(Compiler *c, int end_target) {
  c->loopdepth--;
  int from = (c->loopdepth < 64) ? c->loopbrk[c->loopdepth] : c->nbrk;
  for (int i = from; i < c->nbrk; i++)
    cg_patch_rel(&c->cg, c->brk[i], end_target);
  c->nbrk = from;
}
static void emit_break(Compiler *c) {
  if (c->loopdepth <= 0) return;   /* break outside loop: ignore */
  if (c->nbrk >= c->brkcap) {
    c->brkcap = c->brkcap ? c->brkcap * 2 : 16;
    c->brk = (int *)realloc(c->brk, sizeof(int) * c->brkcap);
  }
  c->brk[c->nbrk++] = cg_emit_rel(&c->cg, OP_JMP, 0);
}

static ExprResult parse_block_multi(Compiler *c, TokKind u1, TokKind u2, TokKind u3) {
  int s2 = c->stop2, s3 = c->stop3;
  c->stop2 = (int)u2;
  c->stop3 = (int)u3;
  ExprResult r = parse_block(c, u1);
  c->stop2 = s2;
  c->stop3 = s3;
  return r;
}
static ExprResult parse_block(Compiler *c, TokKind until) {
  CodeGen *cg = &c->cg;
  /* Extra terminators apply only to THIS block level; nested blocks
   * (loop bodies, function bodies, inner ifs) must not inherit them. */
  int my2 = c->stop2, my3 = c->stop3;
  c->stop2 = -1;
  c->stop3 = -1;
  for (;;) {
    Token t = peek(c);
    if (t.kind == until || t.kind == T_EOF) break;
    if ((int)t.kind == my2 || (int)t.kind == my3) break;
    /* The temp pool is recycled at the start of EVERY statement: at a
     * statement boundary all temporaries of the previous statement are
     * dead.  This keeps c->freereg bounded (without it the register
     * numbers climbed past the C-call staging area and clobbered live
     * locals — see `while`/`for` bodies that mutate their control
     * local).  `let` locals are PERSISTENT slots below the temp
     * high-water, so recycling never touches them. */
    recycle_temps(c);

    /* BRRR sugar: `name := expr` — short local assign (Rust/JS-style).
     * Desugars to `local name = expr`.  Only legal at statement start
     * when `name` is not already a local in the current scope. */
    {
      Token nm0 = peek(c);
      if (nm0.kind == T_NAME && nm0.name &&
          peek2(c).kind == T_OP && peek2(c).op == LOP_SAYEQ) {
        advance(c); advance(c);  /* consume name + := */
        int lr = c->nlocals++;
        if (c->freereg < lr + 1) c->freereg = lr + 1;
        ExprResult e = parse_expr(c);
        if (e.reg != lr) cg_emit(cg, MAKE_ABC(OP_MOVE, lr, e.reg, 0));
        declare_local(c, nm0.name, lr);
        match_op(c, LOP_SEMI);
        continue;
      }
    }
    if (match(c, T_LOCAL)) {
      /* `local function name(...)`: declare FIRST so the body can call
       * itself recursively (the name resolves as an upvalue). */
      if (match(c, T_FUNCTION)) {
        Token fnm = advance(c);
        if (fnm.kind == T_NAME && fnm.name) {
          int lr = c->nlocals++;
          if (c->freereg < lr + 1) c->freereg = lr + 1;
          declare_local(c, fnm.name, lr);
          int reg = parse_function_expr(c);
          cg_emit(cg, MAKE_ABC(OP_MOVE, lr, reg, 0));
        }
        match_op(c, LOP_SEMI);
        continue;
      }
      int nvars = 0, namecap = 8;
      char **names = (char **)malloc(sizeof(char *) * namecap);
      Token nm = peek(c);
      while (nm.kind == T_NAME) {
        if (nvars >= namecap) {     /* BUGFIX: was a hard cap of 8 names */
          namecap *= 2;
          names = (char **)realloc(names, sizeof(char *) * namecap);
        }
        names[nvars++] = nm.name;
        advance(c);
        if (match_op(c, LOP_COMMA)) nm = peek(c);
        else break;
      }
      /* Reserve the slots now (so RHS temps can never alias them) but
       * DECLARE the names only after the RHS is evaluated: in
       * `local x = x + 1` the RHS must see the OUTER x (Lua semantics). */
      int *regs = (int *)malloc(sizeof(int) * (nvars ? nvars : 1));
      for (int i = 0; i < nvars; i++) {
        regs[i] = c->nlocals++;
        if (c->freereg < regs[i] + 1) c->freereg = regs[i] + 1;
      }
      int filled = 0;
      if (match_op(c, LOP_ASSIGN)) {
        for (;;) {
          ExprResult e = parse_expr(c);
          int more = match_op(c, LOP_COMMA);
          if (!more && e.callpc1 && filled < nvars) {
            /* last expression is a call: widen it to fill the rest */
            int want = nvars - filled;
            patch_call_nres(cg, e.callpc1 - 1, want);
            for (int j = 0; j < want; j++)
              cg_emit(cg, MAKE_ABC(OP_MOVE, regs[filled + j], e.reg + j, 0));
            filled = nvars;
          } else if (filled < nvars) {
            if (e.reg != regs[filled])
              cg_emit(cg, MAKE_ABC(OP_MOVE, regs[filled], e.reg, 0));
            filled++;
          }
          if (!more) break;
        }
      }
      /* BUGFIX: missing values are nil (was: stale recycled temps) */
      for (int i = filled; i < nvars; i++)
        cg_emit(cg, MAKE_ABC(OP_NIL, regs[i], 0, 0));
      for (int i = 0; i < nvars; i++)
        declare_local(c, names[i], regs[i]);
      free(regs);
      free(names);
    }
    else if (match(c, T_IF)) {
      /* Lua-style `if e then ... end` */
      /* BUGFIX: the then-block used parse_block(c, T_ELSE), which only
       * stops at `else`/EOF — so `if c then ... end` (no else) swallowed
       * the `end` and the REST OF THE FILE into the then-branch; a false
       * condition skipped all later statements.  Also the false-branch
       * target was the jump-over-else instruction itself.  Now:
       *   cond; IF !cond -> next;  then-body;  JMP end
       *   next: [elseif cond2 ...] [else body] end
       * `elseif` is supported as a chain. */
      int *exits = NULL;
      int nexits = 0, capexits = 0;
      for (;;) {
        ExprResult cond = parse_expr(c);
        accept_colon_or_then(c);
        int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
        parse_block_multi(c, T_ELSE, T_ELSEIF, T_END);
        Token nt = peek(c);
        if (nt.kind == T_ELSE || nt.kind == T_ELSEIF) {
          if (nexits >= capexits) {
            capexits = capexits ? capexits * 2 : 4;
            exits = (int *)realloc(exits, sizeof(int) * capexits);
          }
          exits[nexits++] = cg_emit_rel(cg, OP_JMP, 0);
        }
        cg_patch_rel(cg, ifidx, cg->size);   /* false -> after then-body */
        if (match(c, T_ELSEIF)) {
          recycle_temps(c);
          continue;
        }
        if (match(c, T_ELSE))
          parse_block(c, T_END);
        match(c, T_END);
        break;
      }
      for (int i = 0; i < nexits; i++)
        cg_patch_rel(cg, exits[i], cg->size);
      free(exits);
    }
    else if (match(c, T_WHILE)) {
      int start = cg->size;
      ExprResult cond = parse_expr(c);
      accept_colon_or_do(c); /* `while e:` (Python) or `while e do` */
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      loop_enter(c);
      parse_block(c, T_END);
      match(c, T_END);             /* BUGFIX: consume terminator */
      int jmpback = cg_emit_rel(cg, OP_JMP, 0);
      int end = cg->size;          /* past the back-jump */
      cg_patch_rel(cg, ifidx, end);
      cg_patch_rel(cg, jmpback, start);
      loop_leave(c, end);
    }
    else if (match(c, T_REPEAT)) {
      int start = cg->size;
      loop_enter(c);
      parse_block(c, T_UNTIL);
      match(c, T_UNTIL);           /* BUGFIX: was left in stream -> cond=nil -> infinite loop */
      recycle_temps(c);
      ExprResult cond = parse_expr(c);
      /*
       * `repeat ... until cond` == `while not cond do ... end`.
       * OP_IF jumps when its operand is FALSE, so `OP_IF(cond)` taken
       * means `cond` is false → keep looping (jump to start).  When
       * `cond` is true we fall through and exit.  No back-jump needed.
       */
      int ifidx = cg_emit_rel(cg, OP_IF, cond.reg);
      cg_patch_rel(cg, ifidx, start);
      loop_leave(c, cg->size);
    }
    else if (match(c, T_FOR)) {
      Token nm = advance(c);
      /* BUGFIX/FEATURE: generic for `for k,v in pairs(t) do ... end` was
       * parsed as numeric for: the loop misfired (k,v all nil, body ran
       * once with garbage).  Numeric for has `=` after the first name;
       * anything else is a generic for over an iterator triple
       * (iter,state,ctl) = explist.  Desugared with existing opcodes:
       *   top: tmp=iter(state,ctl); if tmp==nil exit; vars=tmp..; ctl=tmp[0]; body; jmp top
       * Iterator/state/control/vars/tmp all get PERSISTENT slots (below
       * the recycle floor) so statement-boundary temp recycling in the
       * body cannot clobber them. */
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_ASSIGN)) {
        int gcap = 4, gn = 0;
        char **gnames = (char **)malloc(sizeof(char *) * gcap);
        gnames[gn++] = nm.name;
        while (match_op(c, LOP_COMMA)) {
          Token vn = advance(c);
          if (gn >= gcap) { gcap *= 2; gnames = (char **)realloc(gnames, sizeof(char *) * gcap); }
          gnames[gn++] = vn.name;
        }
        advance(c); /* consume `in` (keyword or name token, either way 1 token) */
        int reg_iter = c->nlocals++;
        int reg_state = c->nlocals++;
        int reg_ctl = c->nlocals++;
        int reg_tmp = c->nlocals++;
        int tmpn = gn > 3 ? gn : 3;
        for (int j = 1; j < tmpn; j++) c->nlocals++;
        int *varregs = (int *)malloc(sizeof(int) * (gn ? gn : 1));
        for (int i = 0; i < gn; i++) varregs[i] = c->nlocals++;
        if (c->freereg < c->nlocals + 1) c->freereg = c->nlocals + 1;
        /* explist -> iter,state,ctl (last call widened to fill) */
        int dsts[3]; dsts[0] = reg_iter; dsts[1] = reg_state; dsts[2] = reg_ctl;
        int filled = 0;
        ExprResult last = (ExprResult){0, 0};
        int have_last = 0;
        for (;;) {
          ExprResult e = parse_expr(c);
          int more = match_op(c, LOP_COMMA);
          if (more) {
            if (filled < 3) {
              if (e.reg != dsts[filled]) cg_emit(cg, MAKE_ABC(OP_MOVE, dsts[filled], e.reg, 0));
              filled++;
            }
          } else { last = e; have_last = 1; }
          if (!more) break;
        }
        if (have_last) {
          if (last.callpc1 && filled < 3) {
            int want = 3 - filled;
            patch_call_nres(cg, last.callpc1 - 1, want);
            for (int j = 0; j < want; j++)
              cg_emit(cg, MAKE_ABC(OP_MOVE, dsts[filled + j], last.reg + j, 0));
            filled = 3;
          } else if (filled < 3) {
            if (last.reg != dsts[filled]) cg_emit(cg, MAKE_ABC(OP_MOVE, dsts[filled], last.reg, 0));
            filled++;
          }
        }
        for (int i = filled; i < 3; i++)
          cg_emit(cg, MAKE_ABC(OP_NIL, dsts[i], 0, 0));
        push_scope(c);
        for (int i = 0; i < gn; i++) declare_local(c, gnames[i], varregs[i]);
        int looptop = cg->size;
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_tmp, reg_iter, 0));
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_tmp + 1, reg_state, 0));
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_tmp + 2, reg_ctl, 0));
        int cpc = cg->size;
        cg_emit(cg, MAKE_ABC(OP_CALL, reg_tmp, 2, 1));
        patch_call_nres(cg, cpc, gn);
        int jexit = cg_emit_rel(cg, OP_IF, reg_tmp); /* first result nil/false -> exit */
        for (int i = 0; i < gn; i++)
          cg_emit(cg, MAKE_ABC(OP_MOVE, varregs[i], reg_tmp + i, 0));
        cg_emit(cg, MAKE_ABC(OP_MOVE, reg_ctl, reg_tmp, 0));
        accept_colon_or_do(c);
        loop_enter(c);
        parse_block(c, T_END);
        match(c, T_END);
        int jback = cg_emit_rel(cg, OP_JMP, 0);
        cg_patch_rel(cg, jback, looptop);
        int gend = cg->size;
        cg_patch_rel(cg, jexit, gend);
        loop_leave(c, gend);
        pop_scope(c);
        free(varregs);
        free(gnames);
        continue;
      }
      match_op(c, LOP_ASSIGN);
      ExprResult lo = parse_expr(c);
      match_op(c, LOP_COMMA);
      ExprResult hi = parse_expr(c);
      ExprResult step = (ExprResult){0, 0};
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

      /* BUGFIX: the loop had no pre-test (`for i=5,1` ran once) and a
       * negative step never terminated.  Sign-aware test, evaluated
       * BEFORE every iteration:
       *   test: zero = 0; pos = step > zero
       *         IF pos -> neg_test
       *           cont = ctrl <= hi ; JMP check
       *   neg_test: cont = ctrl >= hi
       *   check: IF cont -> END   (exit when cont false)
       *   body ; ctrl += step ; JMP test
       */
      int reg_zero = c->nlocals++;
      if (c->freereg < c->nlocals + 1) c->freereg = c->nlocals + 1;
      {
        int ci0 = cg_const_num(cg, 0.0);
        cg_emit(cg, MAKE_ABx(OP_LOADK, reg_zero, ci0));
      }
      int test = cg->size;
      cg_emit(cg, MAKE_ABC(OP_GT, reg_tmp, reg_step, reg_zero));
      int jneg = cg_emit_rel(cg, OP_IF, reg_tmp);
      cg_emit(cg, MAKE_ABC(OP_LE, reg_tmp, reg_ctrl, reg_hi));
      int jchk = cg_emit_rel(cg, OP_JMP, 0);
      cg_patch_rel(cg, jneg, cg->size);
      cg_emit(cg, MAKE_ABC(OP_GE, reg_tmp, reg_ctrl, reg_hi));
      cg_patch_rel(cg, jchk, cg->size);
      int jmpend = cg_emit_rel(cg, OP_IF, reg_tmp);
      loop_enter(c);
      parse_block(c, T_END);
      match(c, T_END);              /* BUGFIX: consume terminator */
      cg_emit(cg, MAKE_ABC(OP_ADD, reg_ctrl, reg_ctrl, reg_step));
      int jback = cg_emit_rel(cg, OP_JMP, 0);
      cg_patch_rel(cg, jback, test);
      int end = cg->size;
      cg_patch_rel(cg, jmpend, end);
      loop_leave(c, end);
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
    else if ((peek(c).kind == T_GO || peek(c).kind == T_GOROUTINE) &&
             peek2(c).kind == T_OP && peek2(c).op == LOP_LPAREN) {
      /* `go(f, a, b)` / `goroutine(function() ... end)`: call-style spawn.
       * BUGFIX: this form was never spawned — it only appeared to work
       * because function bodies used to be compiled INLINE (they ran
       * synchronously at definition).  Evaluate fn + args into a
       * contiguous register run and emit OP_GOSPAWN. */
      advance(c);           /* go / goroutine */
      advance(c);           /* ( */
      ExprResult vals[64];
      int nv = 0;
      if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
        do {
          ExprResult e = parse_expr(c);
          if (nv < 64) vals[nv++] = e;
        } while (match_op(c, LOP_COMMA));
      }
      match_op(c, LOP_RPAREN);
      if (nv > 0) {
        int fnreg = fresh_reg(c);
        for (int i = 1; i < nv; i++) fresh_reg(c);
        for (int i = 0; i < nv; i++)
          cg_emit(cg, MAKE_ABC(OP_MOVE, fnreg + i, vals[i].reg, 0));
        cg_emit(cg, MAKE_ABC(OP_GOSPAWN, fnreg, nv - 1, 0));
      }
    }
    else if (match(c, T_GOROUTINE)) {
      /* Go-style `goroutine fn(a, b, ...)` sugar: exact alias of `go`
       * (OP_GOSPAWN + lcoro2 pool).  Reuse the `go` parser path. */
      Token fnTok = peek(c);
      if (fnTok.kind == T_NAME) {
        advance(c);
        int fnreg = fresh_reg(c);
        emit_load_name(c, fnTok.name, fnreg);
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
      Token nt = peek(c);
      if (nt.kind == T_EOF || nt.kind == T_END || nt.kind == T_ELSE ||
          nt.kind == T_ELSEIF || nt.kind == T_UNTIL ||
          (nt.kind == T_OP && nt.op == LOP_SEMI)) {
        cg_emit(cg, MAKE_ABC(OP_RETURN, 0, 0, 0));
      } else {
        /* BUGFIX: `return a, b` — previously only the first value was
         * returned and `, b` was misparsed as following statements.
         * Collect every value into a contiguous run of fresh registers;
         * OP_RETURN A,B moves R(A..A+B-1) down to the caller's slot. */
        ExprResult vals[64];
        int nv = 0;
        do {
          ExprResult e = parse_expr(c);
          if (nv < 64) vals[nv++] = e;
        } while (match_op(c, LOP_COMMA));
        int first = fresh_reg(c);
        for (int i = 1; i < nv; i++) fresh_reg(c);
        for (int i = 0; i < nv; i++)
          cg_emit(cg, MAKE_ABC(OP_MOVE, first + i, vals[i].reg, 0));
        cg_emit(cg, MAKE_ABC(OP_RETURN, first, nv, 0));
      }
    }
    else if (match(c, T_BREAK)) {
      emit_break(c);   /* BUGFIX: was a no-op (`while true do break end` hung) */
    }
    else if (match(c, T_GO)) {
      /* PFK 2.0: `go fn(a, b, ...)` — Go-style: `go` is a keyword that
       * takes a function name (or dotted path) followed by an arg list. */
      Token fnTok = peek(c);
      if (fnTok.kind == T_NAME) {
        advance(c); /* consume fn name */
        /* optional dotted chain: worker.sub */
        int fnreg = fresh_reg(c);
        emit_load_name(c, fnTok.name, fnreg);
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
          emit_load_name(c, nm.name, fnreg);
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
      /* function NAME (params) body end  /  function a.b.c(params) ...
       * `local function` is handled in the T_LOCAL branch above. */
      Token nm = advance(c);
      if (nm.kind == T_NAME && nm.name) {
        /* dotted path a.b.c: OP_GETTABLE the prefix, store the last field */
        int basereg = -1;
        char *last = nm.name;
        /* BUGFIX: the loop indexed with the NEW field, descending one
         * level too deep: `function o.get()` stored into o.get.get
         * (i.e. into nil) so methods were never defined.  basereg must
         * hold the CONTAINER of `last`.  Also supports `function o:m()`
         * which adds an implicit `self` parameter. */
        int is_method = 0;
        for (;;) {
          int dot = match_op(c, LOP_DOT);
          if (!dot) { if (match_op(c, LOP_COLON)) is_method = 1; else break; }
          Token fld = advance(c);
          if (fld.kind != T_NAME || !fld.name) break;
          if (basereg < 0) {
            basereg = fresh_reg(c);
            emit_load_name(c, last, basereg);
          } else {
            int r = fresh_reg(c);
            int keyreg = fresh_reg(c);
            cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg,
                       cg_const_str(cg, intern_string(c->L, last, (unsigned int)strlen(last)))));
            cg_emit(cg, MAKE_ABC(OP_GETTAB, r, basereg, keyreg));
            basereg = r;
          }
          last = fld.name;
          if (is_method) break;
        }
        c->implicit_self = is_method;
        int reg = parse_function_expr(c);
        c->implicit_self = 0;
        if (basereg < 0) {
          /* plain name: local/upvalue if visible, else global */
          emit_store_name(c, last, reg);
        } else {
          int keyreg = fresh_reg(c);
          cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg,
                     cg_const_str(cg, intern_string(c->L, last, (unsigned int)strlen(last)))));
          cg_emit(cg, MAKE_ABC(OP_SETTAB, keyreg, basereg, reg));
        }
      } else {
        /* anonymous `function(...) ... end` as a statement: discard */
        (void)parse_function_expr(c);
      }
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
            /* BUGFIX: `a.b = v` and `a.b(args)` statements.  The old code
             * consumed NAME '.' FIELD, then blindly skipped one token
             * (assumed '='), evaluated the rest and DISCARDED it — so
             * field stores never happened and method-call statements
             * like `ch.send(42)` were silently dropped (no OP_CALL). */
            int basereg = fresh_reg(c);
            emit_load_name(c, lhs.name, basereg);
            while (match_op(c, LOP_DOT)) {
              Token fld = advance(c);
              int keyreg = fresh_reg(c);
              int fci = cg_const_str(cg, intern_string(c->L, fld.name, (unsigned int)strlen(fld.name)));
              cg_emit(cg, MAKE_ABx(OP_LOADK, keyreg, fci));
              Token nx = peek(c);
              if (nx.kind == T_OP && nx.op == LOP_ASSIGN) {
                advance(c); /* '=' */
                ExprResult v = parse_expr(c);
                cg_emit(cg, MAKE_ABC(OP_SETTAB, keyreg, basereg, v.reg));
                break;
              }
              int r = fresh_reg(c);
              cg_emit(cg, MAKE_ABC(OP_GETTAB, r, basereg, keyreg));
              basereg = r;
              if (nx.kind == T_OP && nx.op == LOP_LPAREN) {
                /* call statement on the field: args at r+1.., 0 results */
                advance(c); /* '(' */
                int fnreg = fresh_reg(c);
                cg_emit(cg, MAKE_ABC(OP_MOVE, fnreg, r, 0));
                int narg = 0;
                if (!(peek(c).kind == T_OP && peek(c).op == LOP_RPAREN)) {
                  do {
                    ExprResult a = parse_expr(c);
                    int dest = fnreg + 1 + narg;
                    if (a.reg != dest)
                      cg_emit(cg, MAKE_ABC(OP_MOVE, dest, a.reg, 0));
                    if (c->freereg < dest + 1) c->freereg = dest + 1;
                    narg++;
                  } while (match_op(c, LOP_COMMA));
                }
                match_op(c, LOP_RPAREN);
                cg_emit(cg, MAKE_ABC(OP_CALL, fnreg, narg, 0));
                break;
              }
            }
          } else {
            advance(c); /* consume '=' */
            ExprResult v = parse_expr(c);
            emit_store_name(c, lhs.name, v.reg);   /* local / upvalue / global */
          }
        } else if (is_call) {
          /* Bare function-call statement: the result is discarded, so
           * request 0 results to avoid the C-call copyback clobbering a
           * live local register.  Emit it directly (not via parse_expr,
           * which would request a value). */
          Token fnTok = advance(c);
          parse_call(c, fnTok, 0);
        } else if (lreg >= 0 || resolve_upval(c, lhs.name) >= 0) {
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
  (void)my2; (void)my3;
  return (ExprResult){0, 0};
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

static __thread int g_compile_only = 0;
static __thread T_Closure *g_compile_result = NULL;

/* Compile `src` into a closure WITHOUT touching the VM stack (safe to
 * call from inside a running chunk: load/dofile/require).  The chunk
 * runs as an ordinary 0-arg Lua function. */
extern int pfk_is_bytecode(const char *buf, size_t len);
extern T_Closure *pfk_undump(lua_State *L, const char *buf, size_t len, char *errbuf, size_t errsz);
extern int pfk_undump_push(lua_State *L, const char *buf, size_t len, const char *name);

T_Closure *pfk_compile_closure(lua_State *L, const char *src, size_t len, const char *name) {
  if (pfk_is_bytecode(src, len)) {
    char err[200];
    T_Closure *cl = pfk_undump(L, src, len, err, sizeof err);
    if (!cl) snprintf(L->errbuf, sizeof L->errbuf, "%s: %s", name ? name : "?", err);
    return cl;
  }
  int saved = g_compile_only;
  g_compile_only = 1;
  g_compile_result = NULL;
  compile_push(L, src, len, name);
  g_compile_only = saved;
  return g_compile_result;
}

int compile_push(lua_State *L, const char *src, size_t len, const char *name) {
  if (!g_compile_only && pfk_is_bytecode(src, len))
    return pfk_undump_push(L, src, len, name);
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
  /* R(0) holds the chunk closure itself; locals/temps start at R(1). */
  comp.nlocals = 1;
  push_scope(&comp);
  comp.stack[comp.nscope-1].nextreg = 1;
  comp.freereg = 1;
  comp.stop2 = -1;
  comp.stop3 = -1;
  comp.brk = NULL; comp.nbrk = 0; comp.brkcap = 0; comp.loopdepth = 0;

  parse_block(&comp, T_EOF);

  if (getenv("PFK_DUMP")) {
    CodeGen *_d = &comp.cg;
    fprintf(stderr, "DUMP nconst=%d ncode=%d\n", _d->nconsts, _d->size);
    for (int _k = 0; _k < _d->nconsts; _k++) {
      Const *kk = &_d->consts[_k];
      if (kk->tag == LUA_TNUMBER) fprintf(stderr, "  k%d num %.14g\n", _k, kk->u.n);
      else if (kk->tag == LUA_TSTRING) fprintf(stderr, "  k%d str \"%s\"\n", _k, kk->u.s ? kk->u.s->data : "(null)");
      else fprintf(stderr, "  k%d tag=%d\n", _k, kk->tag);
    }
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
  p->protos = comp.protos;
  p->nprotos = comp.nprotos;

  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 0;
  cl->u.l.p = p;
  cl->u.l.nup = 0;
  cl->u.l.upval = NULL;

  if (g_compile_only) {          /* used by pfk_compile_closure() */
    g_compile_result = cl;
    return 0;
  }

  /* Place the chunk closure at base=PFK_CSTAGE so its local registers
   * [PFK_CSTAGE ..] never collide with the C-call staging area [0 .. narg). */
  ensure_stack_size(L, PFK_CSTAGE + 4);
  L->thread.stack[PFK_CSTAGE].tag = LUA_TFUNCTION;
  L->thread.stack[PFK_CSTAGE].u.cl = cl;
  L->thread.top = PFK_CSTAGE;
  return 0;
}
