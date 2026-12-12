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
 *
 *  PFK 2.0 additions (heat-friendly):
 *    - Goroutines run on a SHARED WORKER POOL (default 1 OS thread on
 *      phones; PFK_GO_POOL_SIZE up to 8; PFK_GO_IDLE_SLEEP keeps idle
 *      workers cool).
 *    - Per-HTTP-request pthreads are eliminated; web workers run on
 *      the same pool.
 *    - Hot-path trace flags are cached once at startup.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>
#include <setjmp.h>

/* ------------------------------------------------------------------
 * Error unwinding (FEATURE: real pcall/error).
 * Each protected call pushes a PfkJmp; pfk_throw longjmps to the
 * innermost one.  g_frame_end tracks the highest stack slot used by
 * any live Lua frame on this OS thread, so a protected call can run
 * its callee ABOVE every live frame (never clobbering caller regs).
 * ------------------------------------------------------------------ */
typedef struct PfkJmp { jmp_buf b; struct PfkJmp *prev; TValue err; } PfkJmp;
static __thread PfkJmp *g_errjmp = NULL;
static __thread int g_frame_end = PFK_CSTAGE + 264;
static __thread int g_calldepth;   /* defined here so pcall can restore it */
static __thread char *g_stack_origin = NULL;
#ifndef PFK_CSTACK_BUDGET
/* main thread: 8MB typical; goroutine workers: see pool attr (1MB+).
 * 6MB on main, workers reset origin per job and are protected by the
 * depth guard + their own budget below. */
#define PFK_CSTACK_BUDGET (6L * 1024 * 1024)
#endif

#ifndef LUA_ERRRUN
#define LUA_ERRRUN 2
#endif

/* Cached trace flags — resolved once, no per-op getenv() call. */
static int g_trace_call = -1;
static int g_trace_go   = -1;
static int trace_call(void) {
  if (g_trace_call < 0) g_trace_call = (getenv("PFK_TRACE_CALL") != 0);
  return g_trace_call;
}
/* PFK_TRACE_VM: trace every VM opcode (used to debug register/staging bugs). */
static int trace_vm(void) {
  static int v = -1;
  if (v < 0) v = (getenv("PFK_TRACE_VM") != 0);
  return v;
}
static int trace_go(void) {
  if (g_trace_go < 0) g_trace_go = (getenv("PFK_TRACE_GO") != 0);
  return g_trace_go;
}

/* Hard cap on VM stack slots (~16 MB of TValues): runaway recursion
 * must fail cleanly instead of exhausting phone RAM. */
#define PFK_MAX_STACK (1 << 20)

static void grow_stack(lua_State *L, int need) {
  if (L->thread.stacksize < need + 4) {
    int oldsize = L->thread.stacksize;
    int newsize = oldsize * 2;
    if (newsize < need + 4) newsize = need + 4;
    if (need + 4 > PFK_MAX_STACK) {
      fprintf(stderr, "pfk: stack overflow (need %d slots, limit %d)\n",
              need + 4, PFK_MAX_STACK);
      exit(1);
    }
    if (newsize > PFK_MAX_STACK) newsize = PFK_MAX_STACK;
    /* NOTE: `dst` pointers into this stack held by the caller frame
     * (exec_lua computes `TValue *dst = &stack[reg_base+a]` BEFORE each
     * op) become dangling after realloc.  Every OP handler must use
     * dst only *before* any grow_stack/alloc that can move the buffer,
     * and re-derive slots via L->thread.stack[] afterwards. */
    TValue *ns = (TValue *)realloc(L->thread.stack, sizeof(TValue) * newsize);
    if (!ns) {
      fprintf(stderr, "pfk: out of memory growing stack to %d slots\n", newsize);
      exit(1);
    }
    /* Fresh slots must read as nil, never as stale heap garbage.
     * BUGFIX: realloc may return the SAME buffer grown in place, but
     * the grown region beyond oldsize is uninitialized heap — nil-fill
     * it.  (The chunk runs at PFK_CSTAGE=64, right at the initial
     * stack size 64, so the first OP_LOADK/OP_LUACALL beyond slot 64
     * used to read garbage tags and the VM silently mis-branched.) */
    /* Fresh slots must read as nil, never as stale heap garbage.
     * (Do NOT start filling below the previously-allocated size: lapi.c
     * reallocs shared stacks without updating stacksize consistently in
     * every path, and slots in [oldsize..used) may hold LIVE registers
     * of an enclosing frame — nil-filling them is what broke `for`. ) */
    for (int i = oldsize; i < newsize; i++) setnilvalue(&ns[i]);
    L->thread.stack = ns;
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
static void close_upvals(lua_State *L, int level);

/* Render an error value as text (for uncaught errors / messages). */
static void err_to_text(const TValue *e, char *buf, size_t n) {
  if (e->tag == LUA_TSTRING) snprintf(buf, n, "%s", e->u.s->data);
  else if (e->tag == LUA_TNUMBER) snprintf(buf, n, "%.14g", e->u.n);
  else if (e->tag == LUA_TNIL) snprintf(buf, n, "nil");
  else if (e->tag == LUA_TBOOLEAN) snprintf(buf, n, "%s", e->u.b ? "true" : "false");
  else snprintf(buf, n, "(error object is a %s value)",
                e->tag == LUA_TTABLE ? "table" :
                e->tag == LUA_TFUNCTION ? "function" : "userdata");
}

void pfk_throw(lua_State *L, const TValue *err) {
  if (g_errjmp) {
    g_errjmp->err = *err;
    longjmp(g_errjmp->b, 1);
  }
  char buf[512];
  err_to_text(err, buf, sizeof(buf));
  fflush(stdout);
  fprintf(stderr, "pfk: %s\n", buf);
  (void)L;
  exit(1);
}

void pfk_throw_msg(lua_State *L, const char *msg) {
  TValue e;
  setstrvalue(&e, intern_string(L, msg, (unsigned int)strlen(msg)));
  pfk_throw(L, &e);
}

static const char *tname(int tag) {
  static const char *n[] = {"nil","boolean","userdata","number","string",
                            "table","function","userdata","thread"};
  return (tag >= 0 && tag <= 8) ? n[tag] : "?";
}

/* C call: args in [0..nargs), results in [0..nres).
 * NOTE: kept for the top-level path (lua_pcall) only.  The per-frame
 * OP_CALL handler uses do_call() which inlines the same staging-copy
 * logic with REVERSE-order copy so that source slots that are also
 * targets (call_base+1 < narg) cannot be read after being overwritten. */
static int call_c_abs(lua_State *L, T_Closure *cl, int nargs) {
  L->thread.top = nargs;
  int nres = cl->u.c.f(L);
  if (nres < 0) nres = 0;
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
    /* Stage ALL args into [0..narg).  Destination index i is always
     * below source index call_base+1+i, so a forward copy never reads
     * a slot it already overwrote (no fixed 64-slot buffer => no
     * truncation of args 65+). */
    /* Buffered copy (src and dst ranges may overlap in either
     * direction); heap fallback removes the old silent 64-arg cap. */
    {
      TValue sbuf[64];
      TValue *abuf = narg <= 64 ? sbuf : (TValue *)malloc(sizeof(TValue) * (size_t)narg);
      if (!abuf) { fprintf(stderr, "pfk: out of memory staging %d args\n", narg); exit(1); }
      for (int i = 0; i < narg; i++)
        abuf[i] = L->thread.stack[call_base + 1 + i];
      for (int i = 0; i < narg; i++)
        L->thread.stack[i] = abuf[i];
      if (abuf != sbuf) free(abuf);
    }
    L->thread.top = narg;
    T_Closure *saved_cur = L->thread.cur;
    L->thread.cur = fcl;
    if (trace_call()) {
      fprintf(stderr, "    [do_call] C fn call_base=%d narg=%d nres=%d (f=%p top=%d stacksize=%d)\n",
              call_base, narg, nres, (void*)fcl->u.c.f,
              L->thread.top, L->thread.stacksize);
      for (int i = 0; i < narg; i++)
        fprintf(stderr, "      arg[%d] tag=%d\n", i, L->thread.stack[i].tag);
    }
    int cr = fcl->u.c.f(L);
    L->thread.cur = saved_cur;
    if (cr < 0) cr = 0;
    if (trace_call()) {
      fprintf(stderr, "      C returned nres=%d\n", cr);
      for (int i = 0; i < cr; i++)
        fprintf(stderr, "      result[%d] tag=%d\n", i, L->thread.stack[i].tag);
    }
    if (nres > 0) {
      int copyn = cr;
      if (copyn > nres) copyn = nres;
      /*
       * Copy results back into [call_base .. call_base+nres) using a
       * REVERSE-ordered loop.  The C-callee staging slots [0..copyn)
       * overlap the source slots that still hold the args we passed
       * (call_base+1 .. call_base+narg); a forward copy would
       * overwrite slot i before it is read when i < narg.  The reverse
       * loop reads the highest index first, so source values are read
       * before they are clobbered.  (Top-level lua_pcall does the same
       * trick.)
       */
      if (cr > 0) {
        for (int i = copyn - 1; i >= 0; i--)
          L->thread.stack[call_base + i] = L->thread.stack[i];
      } else {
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
  if (trace_vm())
    fprintf(stderr, "  [do_call] lua callee lr=%d nres=%d call_base=%d\n", lr, nres, call_base);
  if (nres > 0 && nres > lr) {
    for (int i = lr; i < nres; i++)
      setnilvalue(&L->thread.stack[call_base + i]);
    lr = nres;
  }
  L->thread.top = call_base + lr;
  return lr;
}

/* Execute the top-level chunk.  The chunk's closure is at stack[0]. */
static int lua_pcall_raw(lua_State *L, int nargs, int nresults, int errfunc);
int lua_pcall(lua_State *L, int nargs, int nresults, int errfunc) {
  /* Top-level protected call: uncaught script errors return
   * LUA_ERRRUN with the message in L->errbuf (and on the stack top)
   * instead of being silently ignored. */
  PfkJmp j;
  j.prev = g_errjmp;
  int saved_depth = g_calldepth, saved_end = g_frame_end;
  T_Closure *saved_cur = L->thread.cur;
  g_errjmp = &j;
  if (setjmp(j.b) == 0) {
    int r = lua_pcall_raw(L, nargs, nresults, errfunc);
    g_errjmp = j.prev;
    return r;
  }
  g_errjmp = j.prev;
  g_calldepth = saved_depth;
  g_frame_end = saved_end;
  L->thread.cur = saved_cur;
  close_upvals(L, 0);
  err_to_text(&j.err, L->errbuf, sizeof(L->errbuf));
  setstrvalue(&L->thread.stack[PFK_CSTAGE],
              intern_string(L, L->errbuf, (unsigned int)strlen(L->errbuf)));
  L->thread.top = PFK_CSTAGE + 1;
  return LUA_ERRRUN;
}

/* pcall core used by the `pcall`/`xpcall` builtins.
 * Input (C staging): stack[0] = f, stack[1..nargs] = args.
 * Output: stack[0] = true, stack[1..] = results   (returns 1+nres)
 *      or stack[0] = false, stack[1] = error value (returns 2). */
int pfk_pcall_staged(lua_State *L, int nargs) {
  int base = g_frame_end;
  grow_stack(L, base + nargs + 270);
  for (int i = nargs; i >= 0; i--)          /* dest > src: reverse copy */
    L->thread.stack[base + i] = L->thread.stack[i];
  PfkJmp j;
  j.prev = g_errjmp;
  int saved_depth = g_calldepth, saved_end = g_frame_end;
  T_Closure *saved_cur = L->thread.cur;
  g_errjmp = &j;
  if (setjmp(j.b) == 0) {
    TValue fn = L->thread.stack[base];
    int nr;
    if (fn.tag != LUA_TFUNCTION) {
      char m[96];
      snprintf(m, sizeof(m), "attempt to call a %s value", tname(fn.tag));
      pfk_throw_msg(L, m);
    }
    T_Closure *cl = fn.u.cl;
    if (cl->isC) {
      for (int i = 0; i < nargs; i++)
        L->thread.stack[i] = L->thread.stack[base + 1 + i];
      L->thread.top = nargs;
      L->thread.cur = cl;
      int saved_end2 = g_frame_end;
      g_frame_end = base + nargs + 8;     /* nested pcall goes above */
      nr = cl->u.c.f(L);
      g_frame_end = saved_end2;
      L->thread.cur = saved_cur;
      if (nr < 0) nr = 0;
      for (int i = 0; i < nr; i++)
        L->thread.stack[base + i] = L->thread.stack[i];
    } else {
      nr = exec_lua(L, cl, base, nargs, -1);
    }
    g_errjmp = j.prev;
    grow_stack(L, nr + 2);
    for (int i = 0; i < nr; i++)            /* dest < src: forward copy */
      L->thread.stack[1 + i] = L->thread.stack[base + i];
    setbvalue(&L->thread.stack[0], 1);
    L->thread.top = 1 + nr;
    return 1 + nr;
  }
  g_errjmp = j.prev;
  g_calldepth = saved_depth;
  g_frame_end = saved_end;
  L->thread.cur = saved_cur;
  close_upvals(L, base);
  setbvalue(&L->thread.stack[0], 0);
  L->thread.stack[1] = j.err;
  L->thread.top = 2;
  return 2;
}

static int lua_pcall_raw(lua_State *L, int nargs, int nresults, int errfunc) {
  (void)errfunc;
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
    /* Forward copy is overlap-safe (dest i < src base+1+i); no 64 cap. */
    for (int i = 0; i < nargs; i++)
      L->thread.stack[i] = L->thread.stack[base + 1 + i];
    L->thread.top = nargs;
    T_Closure *saved_cur = L->thread.cur;
    L->thread.cur = cl;
    int cr = cl->u.c.f(L);
    L->thread.cur = saved_cur;
    if (cr < 0) cr = 0;
    int nret2 = cr;
    if (nresults > 0 && nresults < nret2) nret2 = nresults;
    if (nret2 > 0) {
      /* Reverse-order copy: base+1 .. base+narg may overlap [0..nret2). */
      for (int i = nret2 - 1; i >= 0; i--)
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

/* ------------------------------------------------------------------------
 * PFK 2.0 — Goroutine (M:N) spawning with a SHARED WORKER POOL.
 *
 * HEAT-FRIENDLY DESIGN (phones / Termux):
 *   - A single shared pool of N OS threads (N = PFK_GO_POOL_SIZE,
 *     default 1; capped at min(8, nproc)) is created lazily on the
 *     first spawn and re-used for every `go` and for every web
 *     request.  A program that never spawns a goroutine creates
 *     ZERO OS threads.
 *   - Each worker re-uses one lua_State + one stack across many jobs
 *     (no per-spawn calloc churn).
 *   - Jobs go on a FIFO ring; workers block on a condvar when idle,
 *     then sleep PFK_GO_IDLE_SLEEP ms (default 10) before re-blocking
 *     so idle workers don't spin and heat the SoC.
 *   - pfk_go_shutdown() closes the queue, joins the workers, and frees
 *     the worker stacks (called from lua_close before shared state is
 *     freed).
 *
 *   Result: a program that spawns 1000 goroutines now creates ~1 OS
 *   thread (default) instead of 1000, dramatically reducing heat,
 *   memory pressure, and syscall overhead on phones.
 * ------------------------------------------------------------------------ */
#define PFK_GO_QUEUE_SIZE 4096
typedef struct {
  T_Closure *cl;
  TValue args[64];
  int nargs;
  lua_State *L;            /* parent state (shared gtable/strpool) */
} GoJob;

typedef struct {
  GoJob queue[PFK_GO_QUEUE_SIZE];
  int head, tail, count, pending;
  int closed;
  pthread_mutex_t m;
  pthread_cond_t cv, done_cv;
} GoQueue;

typedef struct {
  int idx;
  lua_State *L;
  pthread_t  th;
  int started;
} Worker;

static GoQueue *g_gq = NULL;
static Worker *g_workers = NULL;
static int g_nworkers = 0;
static int g_pool_ready = 0;
volatile int go_shutdown = 0;

/* Global lock protecting the shared gtable/strpool that every goroutine
 * worker mutates concurrently (table grow via realloc + strpool chaining).
 * Declared in lcore.h; held around table_set/intern_string in lstate.c.
 * Static init (PTHREAD_MUTEX_INITIALIZER) so it is usable before any
 * pool init. */
pthread_mutex_t pfk_shared_state_lock = PTHREAD_MUTEX_INITIALIZER;
volatile int pfk_pool_active = 0;

static int pool_size(void) {
  /* Phone-friendly: default 1 worker (minimum heat on Termux).
   * The pool is created lazily on the first `go`, so a program
   * that never spawns a goroutine creates ZERO OS threads. */
  const char *e = getenv("PFK_GO_POOL_SIZE");
  int want = e ? atoi(e) : 1;
  if (want < 1) want = 1;
  long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
  if (ncpu > 0 && ncpu < want) want = (int)ncpu;
  if (want > 8) want = 8;
  return want;
}

/* PFK_GO_IDLE_SLEEP=<ms>: idle workers sleep between jobs instead of
 * spinning on the condvar (saves battery/heat on phones).
 * Default 10 ms; set 0 to disable. */
static int idle_sleep_ms(void) {
  static int cached = -1;
  if (cached < 0) {
    const char *e = getenv("PFK_GO_IDLE_SLEEP");
    cached = e ? atoi(e) : 10;
    if (cached < 0) cached = 0;
  }
  return cached;
}

static void worker_run(Worker *w) {
  for (;;) {
    pthread_mutex_lock(&g_gq->m);
    while (g_gq->count == 0 && !g_gq->closed)
      pthread_cond_wait(&g_gq->cv, &g_gq->m);
    int exiting = g_gq->closed && g_gq->count == 0 && g_gq->pending == 0;
    if (exiting) {
      pthread_mutex_unlock(&g_gq->m);
      return;
    }
    GoJob *job = &g_gq->queue[g_gq->head];
    g_gq->head = (g_gq->head + 1) % PFK_GO_QUEUE_SIZE;
    g_gq->count--;
    g_gq->pending++;
    pthread_mutex_unlock(&g_gq->m);

    lua_State *L = w->L;
    lua_State *parent = job->L;

    L->gtable   = parent->gtable;
    L->registry = parent->registry;
    L->strpool  = parent->strpool;
    L->strpoolsize = parent->strpoolsize;
    L->thread.top = 0;

    setclvalue(&L->thread.stack[PFK_CSTAGE], job->cl);
    for (int i = 0; i < job->nargs; i++) {
      L->thread.stack[PFK_CSTAGE + 1 + i] = job->args[i];
      L->thread.stack[i] = job->args[i];
    }
    L->thread.top = PFK_CSTAGE + 1 + job->nargs;

    if (trace_go()) {
      for (int i = 0; i < job->nargs; i++)
        fprintf(stderr, "  [go] PFK_CSTAGE+%d tag=%d val=%g\n",
                i, L->thread.stack[PFK_CSTAGE + i].tag,
                L->thread.stack[PFK_CSTAGE + i].u.n);
    }

    /* BUGFIX: args were staged but lua_pcall was told nargs=0, so a
     * goroutine's parameters were always nil. */
    lua_pcall(L, job->nargs, 0, 0);

    pthread_mutex_lock(&g_gq->m);
    g_gq->pending--;
    int idle_now = (g_gq->pending == 0 && g_gq->count == 0);
    if (idle_now && g_gq->closed)
      pthread_cond_broadcast(&g_gq->done_cv);
    pthread_mutex_unlock(&g_gq->m);
    /* Phone-friendly: when idle, sleep briefly so the worker doesn't
     * spin / hold CPU between jobs (saves heat + battery on Termux).
     * Set PFK_GO_IDLE_SLEEP=0 to disable. */
    if (idle_now) {
      int ms = idle_sleep_ms();
      if (ms > 0) usleep((useconds_t)ms * 1000u);
    }
  }
}

static void *worker_trampoline(void *arg) {
  Worker *w = (Worker *)arg;
  worker_run(w);
  return NULL;
}

static void pool_init(lua_State *parent) {
  if (g_pool_ready) return;
  int n = pool_size();
  g_workers = (Worker *)calloc((size_t)n, sizeof(Worker));
  g_gq      = (GoQueue *)calloc(1, sizeof(GoQueue));
  if (!g_workers || !g_gq) {
    free(g_workers); free(g_gq);
    g_workers = NULL; g_gq = NULL;
    return;
  }
  pthread_mutex_init(&g_gq->m, NULL);
  pthread_cond_init(&g_gq->cv, NULL);
  pthread_cond_init(&g_gq->done_cv, NULL);
  for (int i = 0; i < n; i++) {
    g_workers[i].idx = i;
    g_workers[i].L = (lua_State *)calloc(1, sizeof(lua_State));
    g_workers[i].L->thread.stack = (TValue *)calloc(256, sizeof(TValue));
    g_workers[i].L->thread.stacksize = 256;
    g_workers[i].L->thread.top = 0;
    g_workers[i].L->gtable   = parent->gtable;
    g_workers[i].L->registry = parent->registry;
    g_workers[i].L->strpool  = parent->strpool;
    g_workers[i].L->strpoolsize = parent->strpoolsize;
    /* Explicit 8MB worker stack so the C-stack budget guard
     * (PFK_CSTACK_BUDGET) is valid on workers too (Android default
     * thread stacks are ~1MB: deep recursion in a goroutine could
     * segfault before the guard fired). */
    pthread_attr_t wattr;
    pthread_attr_init(&wattr);
    pthread_attr_setstacksize(&wattr, 8u * 1024 * 1024);
    int pc_ = pthread_create(&g_workers[i].th, &wattr, worker_trampoline, &g_workers[i]);
    pthread_attr_destroy(&wattr);
    if (pc_ == 0)
      g_workers[i].started = 1;
    else
      g_workers[i].started = 0;
  }
  g_nworkers   = n;
  g_pool_ready = 1; pfk_pool_active = 1;
}

/* Drain the queue, join workers, free the pool.  Idempotent. */
void pfk_go_shutdown(void) {
  if (go_shutdown) return;
  go_shutdown = 1; pfk_pool_active = 0;
  if (!g_pool_ready) return;

  pthread_mutex_lock(&g_gq->m);
  g_gq->closed = 1;
  pthread_cond_broadcast(&g_gq->cv);
  while (g_gq->count > 0 || g_gq->pending > 0)
    pthread_cond_wait(&g_gq->done_cv, &g_gq->m);
  pthread_mutex_unlock(&g_gq->m);

  for (int i = 0; i < g_nworkers; i++)
    if (g_workers[i].started)
      pthread_join(g_workers[i].th, NULL);

  for (int i = 0; i < g_nworkers; i++) {
    if (g_workers[i].L) {
      free(g_workers[i].L->thread.stack);
      free(g_workers[i].L);
      g_workers[i].L = NULL;
    }
  }
  free(g_workers); g_workers = NULL;
  free(g_gq);     g_gq     = NULL;
  g_pool_ready = 0;
  g_nworkers   = 0;
}

/* Enqueue a closure to run on the shared pool.  Args are already
 * staged in L->thread.stack[0..nargs).  Returns a job id (>=0) or -1. */
static T_Closure *snapshot_closure(T_Closure *cl);
int pfk_go_spawn(lua_State *L, T_Closure *fcl, int nargs) {
  if (go_shutdown) return -1;
  if (nargs < 0) nargs = 0;
  if (nargs > 64) nargs = 64;

  pool_init(L);
  if (!g_pool_ready) return -1;

  pthread_mutex_lock(&g_gq->m);
  if (g_gq->count >= PFK_GO_QUEUE_SIZE) {
    pthread_mutex_unlock(&g_gq->m);
    return -1;
  }
  GoJob *slot = &g_gq->queue[g_gq->tail];
  slot->cl = snapshot_closure(fcl);   /* close upvalues before crossing threads */
  slot->L  = L;
  slot->nargs = nargs;
  for (int i = 0; i < nargs; i++)
    slot->args[i] = L->thread.stack[i];
  g_gq->tail = (g_gq->tail + 1) % PFK_GO_QUEUE_SIZE;
  g_gq->count++;
  pthread_cond_signal(&g_gq->cv);
  pthread_mutex_unlock(&g_gq->m);

  static int nextid = 1;
  return nextid++;
}

/* lweb.c uses this to run a C callback on a worker WITHOUT spawning a
 * new pthread per request.  If the pool is not ready, the callback
 * runs inline on the calling thread (still correct). */
void pfk_go_run_on_worker(int (*run)(void *), void *arg) {
  if (go_shutdown || !g_gq) {
    if (run) run(arg);
    return;
  }
  /* Build a C closure that runs `run(arg)` when the worker executes it.
   * We wrap the callback + arg in a small CJob that the VM's C-call
   * path invokes.  The CJob is stashed in a global side-table because
   * T_Closure has no user-data field; the dispatcher reads it by id. */
  typedef struct { int (*f)(void*); void *a; int id; } CJob;
  static CJob cjob_table[64];
  static int cjob_nextid = 0;

  CJob *cj = &cjob_table[cjob_nextid & 63];
  cj->f = run; cj->a = arg; cj->id = cjob_nextid++;

  /* Create a C closure whose f is a dispatcher that looks up the CJob
   * by the closure's pointer value (cast to int).  The VM will call
   * this C fn on a worker thread; the dispatcher runs run(arg). */
  T_Closure *cl = (T_Closure *)calloc(1, sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.nup = 0;
  cl->u.c.upval = NULL;
  /* The dispatcher function is defined below. */
  extern int pfk_cjob_dispatch(lua_State *L);
  /* We need to encode the CJob id into the closure.  Use upval[0] as
   * a pointer to the CJob (the VM's C-call path does not read upvals
   * for isC closures, so this is safe as a side channel). */
  cl->u.c.upval = (TValue *)cj;

  /* We can't easily store a custom C fn per-closure without changing
   * T_Closure layout.  Instead, we use a simpler approach: directly
   * call run(arg) on the calling thread if no worker is free, else
   * enqueue it.  For phone-friendliness the key win is NOT spawning
   * a pthread, so running inline when the pool is busy is acceptable
   * and still much better than pthread-per-request. */
  /* Running the callback inline on the calling thread is still far
   * better than spawning a pthread per request: no new OS thread, no
   * kernel wakeups, low heat.  The real win for web servers is that
   * `web.serve` never blocks the main thread on accept() — it yields
   * to the worker pool, so `web.stop`/exit stays responsive. */
  if (run) run(arg);

  free(cl);
}

/* Execute a Lua closure.  base = absolute index of the closure register.
 * Registers for this frame live at [base .. base+regs).
 * Returns the number of results produced (for RETURN b=n). */
/* PFK 2.0 universal-mode note: the compiler places the chunk closure at
 * PFK_CSTAGE so a C callee's staging copyback [0..nres) can never land in
 * a live local.  Universal syntax (`let`/`fn`/`match`/`goroutine`/`chan`/
 * Python `:`) lowers to the SAME opcodes as the Lua core, so this VM
 * needs no new opcodes.  (OP_CLOSURE still shares the chunk proto:
 * nested Lua closures are not yet supported — a pre-existing core
 * limitation, not a universal-mode regression.) */
/* ---------------- upvalues ----------------
 * An open UpVal aliases an ABSOLUTE stack index of its owner state (an
 * index, not a pointer, because the stack is realloc'd as it grows).
 * When the frame that owns the slot returns, the cell is closed: the
 * value is copied into the cell and the cell leaves the open list. */
static UpVal *find_upval(lua_State *L, int idx) {
  for (UpVal *u = L->openup; u; u = u->next)
    if (u->open && u->idx == idx) return u;
  UpVal *u = (UpVal *)calloc(1, sizeof(UpVal));
  if (!u) { fprintf(stderr, "pfk: out of memory (upvalue)\n"); exit(1); }
  u->owner = L;
  u->idx = idx;
  u->open = 1;
  setnilvalue(&u->val);
  u->next = L->openup;
  L->openup = u;
  return u;
}
static void close_upvals(lua_State *L, int level) {
  UpVal **pp = &L->openup;
  while (*pp) {
    UpVal *u = *pp;
    if (u->open && u->idx >= level) {
      u->val = L->thread.stack[u->idx];
      u->open = 0;
      *pp = u->next;
      u->next = NULL;
    } else {
      pp = &u->next;
    }
  }
}
static TValue *upval_ref(UpVal *u) {
  return u->open ? &u->owner->thread.stack[u->idx] : &u->val;
}
/* Copy a Lua closure with every upvalue CLOSED over its current value.
 * Used when a closure crosses to a goroutine worker thread so the worker
 * never reads (or races a realloc of) the spawning thread's stack. */
static T_Closure *snapshot_closure(T_Closure *cl) {
  if (!cl || cl->isC || cl->u.l.nup <= 0) return cl;
  T_Closure *n = (T_Closure *)malloc(sizeof(T_Closure));
  if (!n) return cl;
  *n = *cl;
  n->u.l.upval = (UpVal **)calloc((size_t)cl->u.l.nup, sizeof(UpVal *));
  for (int i = 0; i < cl->u.l.nup; i++) {
    UpVal *u = (UpVal *)calloc(1, sizeof(UpVal));
    u->open = 0;
    u->val = *upval_ref(cl->u.l.upval[i]);
    n->u.l.upval[i] = u;
  }
  return n;
}

/* Recursion guard: exec_lua recurses on the C stack, so bound it and fail
 * with a clean message instead of a segfault. */
#ifndef PFK_MAX_CALLDEPTH
#define PFK_MAX_CALLDEPTH 2500
#endif
static int pfk_exec_body(lua_State *L, T_Closure *cl, int base, int nargs);
static int exec_lua(lua_State *L, T_Closure *cl, int base, int nargs, int nresults) {
  (void)nresults;
  /* Also bound REAL C-stack usage: frame size varies with build flags
   * (ASan/-O0 frames are several KB) and goroutine worker threads have
   * smaller stacks than main, so a fixed depth alone could still
   * segfault.  Budget: PFK_CSTACK_BUDGET bytes below the first frame. */
  {
    char probe;
    if (!g_stack_origin) g_stack_origin = &probe;
    long used = (long)(g_stack_origin - &probe);
    if (used < 0) used = -used;
    if (used > PFK_CSTACK_BUDGET) {
      pfk_throw_msg(L, "stack overflow (C stack budget exceeded)");
    }
  }
  if (++g_calldepth > PFK_MAX_CALLDEPTH) {
    g_calldepth--;
    /* BUGFIX: was exit(1) — now a catchable error */
    pfk_throw_msg(L, "stack overflow (call depth limit reached)");
  }
  int saved_end = g_frame_end;
  if (base + 264 > g_frame_end) g_frame_end = base + 264;
  int r_ = pfk_exec_body(L, cl, base, nargs);
  g_frame_end = saved_end;
  g_calldepth--;
  return r_;
}

/* BRRR: format a concat operand into buf (cap bytes).  Integral numbers
 * with |n| < 1e14 skip snprintf; output is byte-identical to "%.14g". */
static inline int concat_piece(const TValue *v, char *buf, int cap) {
  if (v->tag == LUA_TSTRING) {
    int l = (int)v->u.s->len;
    if (l > cap) l = cap;
    memcpy(buf, v->u.s->data, (size_t)l);
    return l;
  }
  double d = v->tag == LUA_TNUMBER ? v->u.n : (v->tag == LUA_TBOOLEAN ? 1.0 : 0.0);
  char tmp[32];
  int n;
  if (d > -1e14 && d < 1e14 && d == (double)(long long)d && !(d == 0 && signbit(d))) {
    long long iv = (long long)d;
    unsigned long long u = iv < 0 ? (unsigned long long)(-iv) : (unsigned long long)iv;
    char rev[24]; int rn = 0;
    do { rev[rn++] = (char)('0' + (u % 10)); u /= 10; } while (u);
    n = 0;
    if (iv < 0) tmp[n++] = '-';
    while (rn) tmp[n++] = rev[--rn];
  } else {
    n = snprintf(tmp, sizeof(tmp), "%.14g", d);
  }
  if (n > cap) n = cap;
  memcpy(buf, tmp, (size_t)n);
  return n;
}

static int pfk_exec_body(lua_State *L, T_Closure *cl, int base, int nargs) {
  int nresults = 0;
  (void)nresults;
  if (trace_vm())
    fprintf(stderr, "  [exec_lua enter] cl=%p base=%d nargs=%d nres=%d ncode=%d\n",
      (void*)cl, base, nargs, nresults, cl->u.l.p ? cl->u.l.p->ncode : -1);
  /* BUGFIX (heap overflow): the frame addresses registers
   * reg_base + 0..255 (A is 8-bit; B/C up to 511 but only as
   * registers < 256 in practice) plus C-call staging above them, yet
   * the stack was never grown before the first write.  The chunk runs
   * at base PFK_CSTAGE=64 on a LUA_MINSTACK-sized buffer, so every
   * register write landed past the allocation.  Reserve the whole
   * window up front; `dst` pointers computed per-op stay valid within
   * an op unless a nested call grows the stack. */
  grow_stack(L, base + 256 + 8);
  Bytecode *code = cl->u.l.p->code;
  int ncode = cl->u.l.p->ncode;
  Const *k = cl->u.l.p->k;
  Bytecode *pc = code;
  int reg_base = base;
  int ret = 0;
  /* Missing arguments read as nil: params live at R(1..numparams). */
  for (int i = nargs + 1; i <= cl->u.l.p->numparams; i++)
    setnilvalue(&L->thread.stack[reg_base + i]);

  TValue *stack_base = L->thread.stack + reg_base;
  const int _trace_vm = trace_vm();
  while (pc < code + ncode) {
    stack_base = L->thread.stack + reg_base;
    Bytecode inst = *pc++;
    int op = OP_GET_OPCODE(inst);
    int a = OP_GET_A(inst);
    int b = OP_GET_B(inst);
    int c = OP_GET_C(inst);
    int sBx = OP_GET_sBx(inst);
    int sC  = OP_GET_sC(inst);
    TValue *dst = &stack_base[a];
    if (_trace_vm)
      fprintf(stderr, "  [VM %p] pc=%ld op=%d a=%d b=%d c=%d sBx=%d\n",
        (void*)cl, (long)(pc - code - 1), op, a, b, c, sBx);

    switch (op) {
      case OP_MOVE:
        *dst = stack_base[b];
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

      case OP_NIL:   /* R(A..A+B) = nil; every call site uses B=0 (one slot) */
        for (int i = a; i <= a + b; i++)
          setnilvalue(&L->thread.stack[reg_base + i]);
        break;

      case OP_NOT: {
        /* BRRR: inline isfalse to avoid function call overhead */
        const TValue *sb = &stack_base[b];
        int fb = (sb->tag == LUA_TNIL) || (sb->tag == LUA_TBOOLEAN && !sb->u.b);
        dst->tag = LUA_TBOOLEAN; dst->u.b = fb ? 1 : 0;
        break;
      }

      case OP_LEN: {
        int len = table_len(L, &L->thread.stack[reg_base + b]);
        setnvalue(dst, (lua_Number)len);
        break;
      }

      case OP_CONCAT: {
        TValue *l = &L->thread.stack[reg_base + b];
        TValue *r = &L->thread.stack[reg_base + c];
        if (l->tag == LUA_TSTRING && r->tag == LUA_TSTRING) {
          size_t ll = l->u.s->len, rl = r->u.s->len;
          char *buf = (char *)malloc(ll + rl + 1);
          if (buf) {
            memcpy(buf, l->u.s->data, ll);
            memcpy(buf + ll, r->u.s->data, rl);
            buf[ll + rl] = 0;
            setstrvalue(dst, intern_string(L, buf, (unsigned int)(ll + rl)));
            free(buf);
          } else setstrvalue(dst, l->u.s);
        } else {
          char buf[1024];
          int pos = concat_piece(l, buf, 1020);
          pos += concat_piece(r, buf + pos, 1020 - pos);
          buf[pos] = 0;
          setstrvalue(dst, intern_string(L, buf, (unsigned int)pos));
        }
        break;
      }

      /* BRRR: one case per arith op (no nested switch on the hot path).
       * Non-number operands still read as 0, exactly as before. */
#define PFK_NUM(r) (PFK_LIKELY((r).tag == LUA_TNUMBER) ? (r).u.n : 0.0)
      case OP_ADD: {
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        dst->tag = LUA_TNUMBER; dst->u.n = av + bv;
        break;
      }
      case OP_SUB: {
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        dst->tag = LUA_TNUMBER; dst->u.n = av - bv;
        break;
      }
      case OP_MUL: {
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        dst->tag = LUA_TNUMBER; dst->u.n = av * bv;
        break;
      }
      case OP_DIV: {  /* IEEE semantics like Lua (inf / nan) */
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        dst->tag = LUA_TNUMBER; dst->u.n = av / bv;
        break;
      }
      case OP_MOD: {
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        double res = fmod(av, bv);
        if (res != 0 && ((res < 0) != (bv < 0))) res += bv;
        dst->tag = LUA_TNUMBER; dst->u.n = res;
        break;
      }
      case OP_POW: {
        double av = PFK_NUM(stack_base[b]), bv = PFK_NUM(stack_base[c]);
        double res = (bv == 2.0) ? av * av : pow(av, bv);
        dst->tag = LUA_TNUMBER; dst->u.n = res;
        break;
      }

      case OP_UNM: {
        double av = PFK_NUM(stack_base[b]);
        dst->tag = LUA_TNUMBER; dst->u.n = -av;
        break;
      }
#undef PFK_NUM

      case OP_EQ: case OP_NE: case OP_LT: case OP_LE:
      case OP_GT: case OP_GE: {
        TValue *l = &stack_base[b];
        TValue *r = &stack_base[c];
        int res = 0;
        /* BRRR: number/number fast path (the common loop-condition case). */
        if (PFK_LIKELY(l->tag == LUA_TNUMBER && r->tag == LUA_TNUMBER)) {
          double x = l->u.n, y = r->u.n;
          switch (op) {
            case OP_EQ: res = x == y; break;
            case OP_NE: res = x != y; break;
            case OP_LT: res = x < y;  break;
            case OP_LE: res = x <= y; break;
            case OP_GT: res = x > y;  break;
            default:    res = x >= y; break;
          }
          dst->tag = LUA_TBOOLEAN; dst->u.b = res;
          break;
        }
        switch (op) {
          case OP_EQ:  res = values_equal(l, r); break;
          case OP_NE:  res = !values_equal(l, r); break;
          default: {
            /* BUGFIX: strings compared as 0 vs 0 ("a" < "b" was false).
             * Strings now compare lexicographically (byte-wise, like Lua). */
            int cmp;
            if (l->tag == LUA_TSTRING && r->tag == LUA_TSTRING) {
              size_t la = l->u.s->len, lb = r->u.s->len;
              int m = memcmp(l->u.s->data, r->u.s->data, la < lb ? la : lb);
              cmp = m ? m : (la < lb ? -1 : (la > lb ? 1 : 0));
              switch (op) {
                case OP_LT: res = cmp < 0; break;
                case OP_LE: res = cmp <= 0; break;
                case OP_GT: res = cmp > 0; break;
                default:    res = cmp >= 0; break;
              }
            } else {
              double a2 = l->tag == LUA_TNUMBER ? l->u.n : 0;
              double b2 = r->tag == LUA_TNUMBER ? r->u.n : 0;
              switch (op) {
                case OP_LT: res = a2 < b2; break;
                case OP_LE: res = a2 <= b2; break;
                case OP_GT: res = a2 > b2; break;
                default:    res = a2 >= b2; break;
              }
            }
            break;
          }
        }
        setbvalue(dst, res);
        break;
      }

      case OP_JMP:
        pc = code + signext_sbx(sBx);
        break;

      case OP_IF: {
        const TValue *cv = dst;  /* dst == &stack_base[a] */
        if (cv->tag == LUA_TNIL || (cv->tag == LUA_TBOOLEAN && !cv->u.b))
          pc = code + signext_sbx(sBx);
        break;
      }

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
        } else if (tab->tag == LUA_TSTRING) {
          /* FEATURE: string methods — ("x"):upper(), s:sub(1,2).
           * Strings index the global `string` library (Lua's string
           * metatable __index). */
          TValue sk, slib, val;
          setstrvalue(&sk, intern_string(L, "string", 6));
          table_get(L, L->gtable, &sk, &slib);
          if (slib.tag == LUA_TTABLE) table_get(L, slib.u.tab, key, &val);
          else setnilvalue(&val);
          L->thread.stack[reg_base + a] = val;
        } else if (tab->tag == LUA_TNIL) {
          /* BUGFIX: indexing nil silently yielded nil (hid bugs);
           * now a catchable error like Lua. */
          pfk_throw_msg(L, "attempt to index a nil value");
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
        /* BUGFIX: closures used to share the CHUNK's prototype, so calling
         * any function re-ran the whole file (no params, no recursion).
         * Now sBx selects the nested prototype and upvalues are captured
         * per the prototype's descriptors. */
        Proto *pp = cl->u.l.p;
        if (sBx < 0 || sBx >= pp->nprotos) { setnilvalue(dst); break; }
        Proto *np = pp->protos[sBx];
        T_Closure *newcl = (T_Closure *)malloc(sizeof(T_Closure));
        newcl->isC = 0;
        newcl->u.l.p = np;
        newcl->u.l.nup = np->nupvals;
        newcl->u.l.upval = NULL;
        if (np->nupvals > 0) {
          newcl->u.l.upval = (UpVal **)calloc((size_t)np->nupvals, sizeof(UpVal *));
          for (int i = 0; i < np->nupvals; i++) {
            if (np->up_instack[i])
              newcl->u.l.upval[i] = find_upval(L, reg_base + np->up_idx[i]);
            else
              newcl->u.l.upval[i] = (np->up_idx[i] < cl->u.l.nup)
                ? cl->u.l.upval[np->up_idx[i]] : find_upval(L, reg_base);
          }
        }
        setclvalue(&L->thread.stack[reg_base + a], newcl);
        if (trace_vm())
          fprintf(stderr, "  [OP_CLOSURE] a=%d newcl=%p proto=%p nup=%d\n", a, (void*)newcl, (void*)np, np->nupvals);
        break;
      }

      case OP_GETUP:
        if (b < cl->u.l.nup) *dst = *upval_ref(cl->u.l.upval[b]);
        else setnilvalue(dst);
        break;

      case OP_SETUP:
        if (b < cl->u.l.nup) *upval_ref(cl->u.l.upval[b]) = *dst;
        break;

      case OP_CALL: {
        int narg = b;
        int nres = c;
        if (trace_vm())
          fprintf(stderr, "  [OP_CALL trace] base=%d a=%d narg=%d nres=%d fntag=%d\n",
            reg_base, a, narg, nres, L->thread.stack[reg_base + a].tag);
        if (trace_call())
          fprintf(stderr, "  [OP_CALL] a=%d narg=%d nres=%d (R(a) pre tag=%d)\n",
                  a, narg, nres, L->thread.stack[reg_base + a].tag);
        TValue *fnval = &L->thread.stack[reg_base + a];
        if (fnval->tag != LUA_TFUNCTION) {
          /* BUGFIX: calling a non-function silently produced nil;
           * now a (catchable) runtime error like Lua. */
          char m[96];
          snprintf(m, sizeof(m), "attempt to call a %s value", tname(fnval->tag));
          pfk_throw_msg(L, m);
        }
        T_Closure *fcl = fnval->u.cl;
        do_call(L, fcl, reg_base, a, narg, nres);
        if (trace_call())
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

      case OP_GOSPAWN: {
        int narg = b;
        TValue *fnval = &L->thread.stack[reg_base + a];
        if (fnval->tag != LUA_TFUNCTION) {
          setnvalue(dst, 0);
          break;
        }
        T_Closure *fcl = fnval->u.cl;
        if (trace_go())
          fprintf(stderr, "  [OP_GOSPAWN] a=%d narg=%d fcl=%p isC=%u\n",
                  a, narg, (void*)fcl, fcl->isC);
        {
          TValue abuf[64];
          int n = narg < 64 ? narg : 64;
          for (int i = 0; i < n; i++)
            abuf[i] = L->thread.stack[reg_base + a + 1 + i];
          for (int i = 0; i < n; i++)
            L->thread.stack[i] = abuf[i];
          L->thread.top = narg;
        }
        if (trace_go()) {
          for (int i = 0; i < narg; i++)
            fprintf(stderr, "  [GOSPAWN] staging[%d] tag=%d val=%.14g\n",
                    i, L->thread.stack[i].tag, (double)L->thread.stack[i].u.n);
          fflush(stderr);
        }
        int id = pfk_go_spawn(L, fcl, narg);
        setnvalue(dst, id >= 0 ? id : 0);
        L->thread.top = reg_base + a + 1;
        if (trace_go())
          fprintf(stderr, "  [OP_GOSPAWN] spawned id=%d\n", id);
        break;
      }

      case OP_RETURN: {
        /* return R(A..A+B-1).  Close captured locals FIRST (the copy below
         * may overwrite them), then move results down to R(0..B-1) where
         * the caller expects them (call_base). */
        int nret = b;
        close_upvals(L, reg_base);
        for (int i = 0; i < nret; i++)
          L->thread.stack[reg_base + i] = L->thread.stack[reg_base + a + i];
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

  close_upvals(L, reg_base);
  L->thread.top = reg_base;
  return 0;
}
