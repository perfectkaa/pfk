/* lvm.c — PFK bytecode virtual machine.
 *
 *  Stack model (simplified):
 *    The compiler emits code for ONE chunk.  The chunk's closure is
 *    placed at stack[0]; its registers live at stack[0..].  C calls
 *    are invoked with arguments copied to absolute stack[0..nargs),
 *    and results are returned in stack[0..nres) — the C standard
 *    library functions (lbaselib.c) read/write those absolute slots.
 *
 *    Lua calls are recursive: exec_lua() is invoked directly for
 *    the callee's prototype, reusing the same stack with a new base.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef LUA_ERRRUN
#define LUA_ERRRUN 2
#endif

static void grow_stack(lua_State *L, int need) {
  if (L->thread.stacksize < need + 4) {
    int newsize = L->thread.stacksize * 2;
    if (newsize < need + 4) newsize = need + 4;
    L->thread.stack = (TValue *)realloc(L->thread.stack, sizeof(TValue) * newsize);
    L->thread.stacksize = newsize;
  }
}

static int signext_sbx(int sBx) {
  return (sBx & 0x2000) ? (sBx | 0xFFFFC000) : sBx;
}
static int signext_sc(int sC) {
  return (sC & 0x100) ? (sC | 0xFFFFFE00) : sC;
}

/* Forward: recursive Lua call */
static int exec_lua(lua_State *L, T_Closure *cl, int base, int nargs, int nresults);

/* C call: args in [0..nargs), results in [0..nres).
 * NOTE: kept for the top-level path (lua_pcall) only.  The per-frame
 * OP_CALL handler uses do_call() which inlines the same staging-copy
 * logic with REVERSE-order copy so that source slots that are also
 * targets (call_base+1 < narg) cannot be read after being overwritten. */
static int call_c_abs(lua_State *L, T_Closure *cl, int nargs) {
  L->thread.top = nargs;
  int nres = cl->u.c.f(L);
  if (nres < 0) nres = 0;
  /* C builtins (print etc.) write their results into the absolute low
   * slots [0..nres).  Reset top to 0 so the caller does NOT copy them
   * back over local registers (which are reused); when a C call is used
   * for a value, parse_call() has already copied the result out. */
  L->thread.top = 0;
  return nres;
}

/* Perform a CALL at the current base.
 * fn is in register 'a' of the current frame (absolute index = reg_base + a).
 * Args are in registers a+1 .. a+narg.
 * Results go back into a .. a+nres-1.
 * Returns the number of results produced. */
static int do_call(lua_State *L, T_Closure *fcl, int reg_base, int a, int narg, int nres) {
  int call_base = reg_base + a;
  TValue *fn = &L->thread.stack[call_base];

  if (fn->tag != LUA_TFUNCTION) {
    setnilvalue(&L->thread.stack[call_base]);
    if (nres > 1)
      for (int i = 1; i < nres; i++)
        setnilvalue(&L->thread.stack[call_base + i]);
    return 1;
  }

  grow_stack(L, call_base + narg + 4);

  if (fcl->isC) {
    /* Copy args into the absolute staging slots [0..narg).  The caller's
     * argument slots are reg_base+a+1..a+narg; when a < narg these can
     * ALIAS the staging slots, so a straight forward copy would clobber
     * not-yet-copied sources.  Copy into a small local buffer first,
     * then install it in [0..narg) before the C fn runs. */
    TValue abuf[64];
    int n = narg < 64 ? narg : 64;
    for (int i = 0; i < n; i++)
      abuf[i] = L->thread.stack[call_base + 1 + i];
    for (int i = 0; i < n; i++)
      L->thread.stack[i] = abuf[i];
    L->thread.top = narg;
    if (getenv("PFK_TRACE_CALL")) {
      fprintf(stderr, "    [do_call] C fn call_base=%d narg=%d nres=%d (f=%p top=%d stacksize=%d)\n",
              call_base, narg, nres, (void*)fcl->u.c.f,
              L->thread.top, L->thread.stacksize);
      for (int i = 0; i < narg; i++)
        fprintf(stderr, "      arg[%d] tag=%d\n", i, L->thread.stack[i].tag);
    }
    int cr = fcl->u.c.f(L);
    if (cr < 0) cr = 0;
    if (getenv("PFK_TRACE_CALL")) {
      fprintf(stderr, "      C returned nres=%d\n", cr);
      for (int i = 0; i < cr; i++)
        fprintf(stderr, "      result[%d] tag=%d\n", i, L->thread.stack[i].tag);
    }
    /* Copy up to cr results back into R(a) in the caller's frame.
     * C callees are always in dedicated temp regs (never a live local)
     * so this copyback is safe.  Slots cr..nres-1 are nil-filled.
     *
     * CRITICAL: when cr == 0 (the C fn produced no result, e.g. print),
     * R(a) still holds the *function* we loaded before the call.  If
     * the caller wanted a value (nres > 0) we must explicitly nil-fill
     * R(a) so the caller does not mistake the function for the result. */
    if (nres > 0) {
      int copyn = cr;
      if (copyn > nres) copyn = nres;
      if (cr > 0) {
        for (int i = 0; i < copyn; i++)
          L->thread.stack[call_base + i] = L->thread.stack[i];
      } else {
        /* no results: nil-fill all requested slots */
        for (int i = 0; i < nres; i++)
          setnilvalue(&L->thread.stack[call_base + i]);
      }
      for (int i = copyn; i < nres; i++)
        setnilvalue(&L->thread.stack[call_base + i]);
      L->thread.top = call_base + nres;
    }
    return cr;
  }

  int lr = exec_lua(L, fcl, call_base, narg, nres);
  if (nres > 0 && nres > lr) {
    for (int i = lr; i < nres; i++)
      setnilvalue(&L->thread.stack[call_base + i]);
    lr = nres;
  }
  L->thread.top = call_base + lr;
  return lr;
}

/* Execute the top-level chunk.  The chunk's closure is at stack[0]. */
int lua_pcall(lua_State *L, int nargs, int nresults, int errfunc) {
  (void)errfunc;
  /* The chunk closure and its LOCAL registers both live at base=PFK_CSTAGE,
   * so the C-call staging region (absolute [0..narg)) can never alias a
   * live local.  compile_push places the closure at stack[PFK_CSTAGE]. */
  int base = PFK_CSTAGE;
  TValue *fn = &L->thread.stack[base];

  grow_stack(L, base + nargs + 4);

  if (fn->tag != LUA_TFUNCTION) {
    L->thread.top = base + 1;
    setstrvalue(&L->thread.stack[base],
      intern_string(L, "attempt to call a non-function", 30));
    return LUA_ERRRUN;
  }

  T_Closure *cl = fn->u.cl;
  int nret;
  if (cl->isC) {
    /* Top-level chunk is C.  Args sit in [base+1 .. base+nargs).
     * Stage them into [0..nargs) via a buffer (aliasing-safe), run
     * the C fn, then publish its results into [base .. base+nret). */
    TValue abuf[64];
    int nn = nargs < 64 ? nargs : 64;
    for (int i = 0; i < nn; i++)
      abuf[i] = L->thread.stack[base + 1 + i];
    for (int i = 0; i < nn; i++)
      L->thread.stack[i] = abuf[i];
    L->thread.top = nargs;
    int cr = cl->u.c.f(L);
    if (cr < 0) cr = 0;
    int nret2 = cr;
    if (nresults > 0 && nresults < nret2) nret2 = nresults;
    if (nret2 > 0) {
      for (int i = 0; i < nret2; i++)
        L->thread.stack[base + i] = L->thread.stack[i];
      for (int i = nret2; i < nresults; i++)
        setnilvalue(&L->thread.stack[base + i]);
      L->thread.top = base + nret2;
    } else {
      L->thread.top = base;
    }
    nret = cr;
  } else {
    nret = exec_lua(L, cl, base, nargs, nresults);
    if (nresults > 0 && nresults > nret) {
      for (int i = nret; i < nresults; i++)
        setnilvalue(&L->thread.stack[base + i]);
      nret = nresults;
    }
    L->thread.top = base + nret;
  }

  return 0;
}

int lua_call(lua_State *L, int nargs, int nresults) {
  return lua_pcall(L, nargs, nresults, 0);
}

/* Execute a Lua closure.  base = absolute index of the closure register.
 * Registers for this frame live at [base .. base+regs).
 * Returns the number of results produced (for RETURN b=n). */
static int exec_lua(lua_State *L, T_Closure *cl, int base, int nargs, int nresults) {
  (void)nargs;
  (void)nresults;
  Bytecode *code = cl->u.l.p->code;
  int ncode = cl->u.l.p->ncode;
  Const *k = cl->u.l.p->k;
  Bytecode *pc = code;
  int reg_base = base;
  int ret = 0;

  while (pc < code + ncode) {
    Bytecode inst = *pc++;
    int op = OP_GET_OPCODE(inst);
    int a = OP_GET_A(inst);
    int b = OP_GET_B(inst);
    int c = OP_GET_C(inst);
    int sBx = OP_GET_sBx(inst);
    int sC  = OP_GET_sC(inst);
    TValue *dst = &L->thread.stack[reg_base + a];

    switch (op) {
      case OP_MOVE:
        *dst = L->thread.stack[reg_base + b];
        break;

      case OP_LOADK: {
        Const *kv = &k[sBx];
        switch (kv->tag) {
          case LUA_TNUMBER:  setnvalue(dst, kv->u.n); break;
          case LUA_TBOOLEAN: setbvalue(dst, kv->u.b); break;
          case LUA_TSTRING:  setstrvalue(dst, kv->u.s); break;
          default:           setnilvalue(dst); break;
        }
        break;
      }

      case OP_LOADI:
        setnvalue(dst, (lua_Number)sBx);
        break;

      case OP_NIL:
        for (int i = a; i <= a + b; i++)
          setnilvalue(&L->thread.stack[reg_base + i]);
        break;

      case OP_NOT:
        setbvalue(dst, isfalse(&L->thread.stack[reg_base + b]) ? 1 : 0);
        break;

      case OP_LEN: {
        int len = table_len(L, &L->thread.stack[reg_base + b]);
        setnvalue(dst, (lua_Number)len);
        break;
      }

      case OP_CONCAT: {
        TValue *l = &L->thread.stack[reg_base + b];
        TValue *r = &L->thread.stack[reg_base + c];
        char buf[1024];
        int pos = 0;
        if (l->tag == LUA_TSTRING) {
          int ll = (int)l->u.s->len;
          if (ll > 1020) ll = 1020;
          memcpy(buf + pos, l->u.s->data, ll); pos += ll;
        } else {
          char tmp[32];
          int n = snprintf(tmp, 32, "%.14g",
            l->tag == LUA_TNUMBER ? l->u.n :
            (l->tag == LUA_TBOOLEAN ? 1.0 : 0.0));
          if (n > 1020 - pos) n = 1020 - pos;
          memcpy(buf + pos, tmp, n); pos += n;
        }
        if (r->tag == LUA_TSTRING) {
          int rl = (int)r->u.s->len;
          if (rl > 1020 - pos) rl = 1020 - pos;
          memcpy(buf + pos, r->u.s->data, rl); pos += rl;
        } else {
          char tmp[32];
          int n = snprintf(tmp, 32, "%.14g",
            r->tag == LUA_TNUMBER ? r->u.n :
            (r->tag == LUA_TBOOLEAN ? 1.0 : 0.0));
          if (n > 1020 - pos) n = 1020 - pos;
          memcpy(buf + pos, tmp, n); pos += n;
        }
        buf[pos] = 0;
        setstrvalue(dst, intern_string(L, buf, (unsigned int)pos));
        break;
      }

      case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
      case OP_MOD: case OP_POW: {
        double av = L->thread.stack[reg_base + b].tag == LUA_TNUMBER
                   ? L->thread.stack[reg_base + b].u.n : 0;
        double bv = L->thread.stack[reg_base + c].tag == LUA_TNUMBER
                   ? L->thread.stack[reg_base + c].u.n : 0;
        double res;
        switch (op) {
          case OP_ADD: res = av + bv; break;
          case OP_SUB: res = av - bv; break;
          case OP_MUL: res = av * bv; break;
          case OP_DIV: res = (bv == 0) ? 0 : av / bv; break;
          case OP_MOD: {
            res = fmod(av, bv);
            if (res != 0 && ((res < 0) != (bv < 0))) res += bv;
            break;
          }
          case OP_POW: res = pow(av, bv); break;
          default: res = 0;
        }
        setnvalue(dst, res);
        break;
      }

      case OP_UNM: {
        double av = L->thread.stack[reg_base + b].tag == LUA_TNUMBER
                   ? L->thread.stack[reg_base + b].u.n : 0;
        setnvalue(dst, -av);
        break;
      }

      case OP_EQ: case OP_NE: case OP_LT: case OP_LE:
      case OP_GT: case OP_GE: {
        TValue *l = &L->thread.stack[reg_base + b];
        TValue *r = &L->thread.stack[reg_base + c];
        int res = 0;
        switch (op) {
          case OP_EQ:  res = values_equal(l, r); break;
          case OP_NE:  res = !values_equal(l, r); break;
          case OP_LT: {
            double a2 = l->tag == LUA_TNUMBER ? l->u.n : 0;
            double b2 = r->tag == LUA_TNUMBER ? r->u.n : 0;
            res = a2 < b2; break;
          }
          case OP_LE: {
            double a2 = l->tag == LUA_TNUMBER ? l->u.n : 0;
            double b2 = r->tag == LUA_TNUMBER ? r->u.n : 0;
            res = a2 <= b2; break;
          }
          case OP_GT: {
            double a2 = l->tag == LUA_TNUMBER ? l->u.n : 0;
            double b2 = r->tag == LUA_TNUMBER ? r->u.n : 0;
            res = a2 > b2; break;
          }
          case OP_GE: {
            double a2 = l->tag == LUA_TNUMBER ? l->u.n : 0;
            double b2 = r->tag == LUA_TNUMBER ? r->u.n : 0;
            res = a2 >= b2; break;
          }
        }
        setbvalue(dst, res);
        break;
      }

      case OP_JMP:
        pc = code + signext_sbx(sBx);
        break;

      case OP_IF:
        if (isfalse(&L->thread.stack[reg_base + a]))
          pc = code + signext_sbx(sBx);
        break;

      case OP_IFEQ:
        if (values_equal(&L->thread.stack[reg_base + a],
                         &L->thread.stack[reg_base + b]))
          pc = code + signext_sc(sC);
        break;

      case OP_GETTAB: {
        TValue *tab = &L->thread.stack[reg_base + b];
        TValue *key = &L->thread.stack[reg_base + c];
        if (tab->tag == LUA_TTABLE) {
          TValue val;
          table_get(L, tab->u.tab, key, &val);
          *dst = val;
        } else {
          setnilvalue(dst);
        }
        break;
      }

      case OP_SETTAB: {
        TValue *tab = &L->thread.stack[reg_base + b];
        TValue *key = &L->thread.stack[reg_base + a];
        TValue *val = &L->thread.stack[reg_base + c];
        if (tab->tag == LUA_TTABLE)
          table_set(L, tab->u.tab, key, val);
        break;
      }

      case OP_GETG: {
        /* Emitted as MAKE_ABx(OP_GETG, reg, constIndex) so the
         * constant-pool index is in sBx (bits 16-29), not in a. */
        Const *kv = &k[sBx];
        if (kv->tag == LUA_TSTRING) {
          TValue key, val;
          setstrvalue(&key, kv->u.s);
          table_get(L, L->gtable, &key, &val);
          *dst = val;
        } else {
          setnilvalue(dst);
        }
        break;
      }

      case OP_SETG: {
        /* Emitted as MAKE_ABC(OP_SETG, ci, 0, vreg):
         *   a (bits 8-15)  = constant index (global name)
         *   c (bits 25-33) = source register holding the value */
        Const *kv = &k[a];
        TValue *src = &L->thread.stack[reg_base + c];
        if (kv->tag == LUA_TSTRING) {
          TValue key;
          setstrvalue(&key, kv->u.s);
          table_set(L, L->gtable, &key, src);
        }
        break;
      }

      case OP_NEWTABLE: {
        T_Table *t = (T_Table *)malloc(sizeof(T_Table));
        memset(t, 0, sizeof(*t));
        t->array = (TValue *)calloc(1, sizeof(TValue));
        setnilvalue(&t->array[0]);
        t->nasize = 0;
        t->hash = (T_Node *)calloc(4, sizeof(T_Node));
        for (int i = 0; i < 4; i++) {
          setnilvalue(&t->hash[i].key);
          setnilvalue(&t->hash[i].val);
        }
        t->nhsize = 4;
        t->metatable = NULL;
        settabvalue(dst, t);
        break;
      }

      case OP_CLOSURE: {
        T_Closure *newcl = (T_Closure *)malloc(sizeof(T_Closure));
        newcl->isC = 0;
        newcl->u.l.p = cl->u.l.p;
        newcl->u.l.nup = 0;
        newcl->u.l.upval = NULL;
        setclvalue(dst, newcl);
        break;
      }

      case OP_CALL: {
        int narg = b;
        int nres = c;
        if (getenv("PFK_TRACE_CALL"))
          fprintf(stderr, "  [OP_CALL] a=%d narg=%d nres=%d (R(a) pre tag=%d)\n",
                  a, narg, nres, L->thread.stack[reg_base + a].tag);
        TValue *fnval = &L->thread.stack[reg_base + a];
        if (fnval->tag != LUA_TFUNCTION) {
          setnilvalue(dst);
          break;
        }
        T_Closure *fcl = fnval->u.cl;
        do_call(L, fcl, reg_base, a, narg, nres);
        if (getenv("PFK_TRACE_CALL"))
          fprintf(stderr, "  [OP_CALL] post: R(a) tag=%d\n", L->thread.stack[reg_base + a].tag);
        break;
      }

      case OP_TAILCALL: {
        int narg = b;
        int nres = c;
        TValue *fnval = &L->thread.stack[reg_base + a];
        if (fnval->tag == LUA_TFUNCTION) {
          T_Closure *fcl = fnval->u.cl;
          do_call(L, fcl, reg_base, a, narg, nres);
        }
        break;
      }

      case OP_RETURN: {
        int nret = b;
        L->thread.top = reg_base + nret;
        ret = nret;
        return ret;
      }

      case OP_CLOSE:
        break;

      case OP_FORPREP: {
        L->thread.stack[reg_base + a] = L->thread.stack[reg_base + b];
        if (b != c)
          L->thread.stack[reg_base + a + 2] = L->thread.stack[reg_base + c];
        pc = code + signext_sbx(sBx);
        break;
      }

      case OP_FORLOOP: {
        double ctrl = L->thread.stack[reg_base + a].u.n;
        double step = L->thread.stack[reg_base + a + 2].u.n;
        double limit = L->thread.stack[reg_base + a + 1].u.n;
        if ((step > 0 && ctrl + step < limit + 1e-9) ||
            (step < 0 && ctrl + step > limit - 1e-9)) {
          ctrl += step;
          L->thread.stack[reg_base + a].u.n = ctrl;
          pc = code + signext_sbx(sBx);
        }
        break;
      }

      default:
        break;
    }
  }

  L->thread.top = reg_base;
  return 0;
}
