/* lcoro2.c — PFK 2.0 goroutine + channel standard library.
 *
 *  Exposes:
 *    global `go(fn, ...)` — already wired by the OP_GOSPAWN opcode;
 *      this module registers a C-side `go` that mirrors it so `go` also
 *      works as an expression.
 *
 *    `coro` module:
 *      - coro.now()        -> goroutine id (main = 0)
 *      - coro.idle_count() -> number of spawned goroutines (approx)
 *      - coro.barrier(n)   -> returns a function that blocks until n
 *                             goroutines have called it (countdown).
 *      - coro.sleep(ms)    -> blocks the current OS thread `ms` millis.
 *
 *    `chan.new()` -> table with .send(v) and .recv()
 *      send is lock-free (single producer assumed); recv blocks on a
 *      pthread_cond until a value is present.  A `close()` marks the
 *      chan dead; subsequent recv returns nil.
 *
 * Implementation note: channels use a small ring of TValues guarded by
 * a pthread mutex + cond.  No GC — the caller is responsible for
 * `chan.free(c)` at end of use (or just leak for tiny programs).
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

/* ---- helpers ------------------------------------------------------- */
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

static T_Table *new_table(lua_State *L) {
  (void)L;
  T_Table *t = (T_Table *)calloc(1, sizeof(T_Table));
  t->array = (TValue *)calloc(1, sizeof(TValue));
  setnilvalue(&t->array[0]);
  t->hash = (T_Node *)calloc(8, sizeof(T_Node));
  t->nhsize = 8;
  t->metatable = NULL;
  return t;
}

/* Helper: store a C function closure into `parent` under string `name`. */
static void put_cfunc(lua_State *L, T_Table *parent, const char *name, lua_CFunction f) {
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

/* Helper: store a TValue into a table under a string key. */
static void put_value(lua_State *L, T_Table *parent, const char *name, TValue *val) {
  TValue key;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  table_set(L, parent, &key, val);
}

/* Forward decl so box_chan can be defined before the full Chan body. */
typedef struct {
  TValue buf[64];
  int head, tail, count;
  int closed;
  pthread_mutex_t m;
  pthread_cond_t  cv;
} Chan;

/* Retrieve the Chan pointer stored in a channel-box table under "__chan".
 * Returns NULL if the table is not a valid box. */
static Chan *box_chan(T_Table *box) {
  if (!box) return NULL;
  /* Scan the hash part for the "__chan" key. */
  for (int i = 0; i < box->nhsize; i++) {
    T_Node *n = &box->hash[i];
    if (n->key.tag == LUA_TNIL) continue;
    if (n->key.tag == LUA_TSTRING && n->key.u.s &&
        n->key.u.s->len == 6 &&
        memcmp(n->key.u.s->data, "__chan", 6) == 0) {
      return (Chan *)n->val.u.ptr;
    }
  }
  return NULL;
}

/* ---- barrier ------------------------------------------------------- */
typedef struct {
  int target;
  int reached;
  int done;
  pthread_mutex_t m;
  pthread_cond_t  c;
} Barrier;

static int barrier_new(lua_State *L) {
  int n = (int)L->thread.stack[0].u.n;
  if (n < 1) n = 1;
  Barrier *b = (Barrier *)calloc(1, sizeof(Barrier));
  b->target = n;
  pthread_mutex_init(&b->m, NULL);
  pthread_cond_init(&b->c, NULL);
  TValue *slot = &L->thread.stack[0];
  setpvalue(slot, b);
  slot->tag = LUA_TLIGHTUSERDATA;
  return 1;
}
static int barrier_hit(lua_State *L) {
  Barrier *b = (Barrier *)L->thread.stack[0].u.ptr;
  pthread_mutex_lock(&b->m);
  b->reached++;
  int last = (b->reached >= b->target);
  if (last) b->done = 1;
  pthread_cond_broadcast(&b->c);
  pthread_mutex_unlock(&b->m);
  return 0;
}
static int barrier_wait(lua_State *L) {
  Barrier *b = (Barrier *)L->thread.stack[0].u.ptr;
  pthread_mutex_lock(&b->m);
  while (!b->done)
    pthread_cond_wait(&b->c, &b->m);
  pthread_mutex_unlock(&b->m);
  return 0;
}

/* ---- channel ------------------------------------------------------- */
static int chan_send(lua_State *L);
static int chan_recv(lua_State *L);
static int chan_close(lua_State *L);

static Chan *chan_make(void) {
  Chan *c = (Chan *)calloc(1, sizeof(Chan));
  pthread_mutex_init(&c->m, NULL);
  pthread_cond_init(&c->cv, NULL);
  return c;
}
/* Bound method closure: stashes the Chan* in the closure's upval slot
 * (the VM's C-call path does not read upvals for isC closures, so this
 * is a safe side channel — same trick as CJob ids in lvm.c).  Method
 * calls like ch.send(v) stage only the *arguments* at stack[0..], so
 * self_chan() must recover the channel from L->thread.cur, not stack. */
static void put_bound_cfunc(lua_State *L, T_Table *parent, const char *name,
                            lua_CFunction f, Chan *c) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.f = f;
  cl->u.c.nup = 1;
  cl->u.c.upval = (TValue *)(void *)c;
  setclvalue(&val, cl);
  table_set(L, parent, &key, &val);
}

static int chan_new(lua_State *L) {
  Chan *c = chan_make();
  T_Table *box = new_table(L);
  /* Stash the Chan pointer under "__chan" so method-call C closures
   * can recover it from the box table (the self passed by the VM). */
  {
    TValue key, val;
    T_String *s = intern_string(L, "__chan", 6);
    setstrvalue(&key, s);
    setpvalue(&val, c);
    val.tag = LUA_TLIGHTUSERDATA;
    table_set(L, box, &key, &val);
  }
  put_bound_cfunc(L, box, "send", chan_send, c);
  put_bound_cfunc(L, box, "recv", chan_recv, c);
  put_bound_cfunc(L, box, "close", chan_close, c);
  TValue *slot = &L->thread.stack[0];
  settabvalue(slot, box);
  slot->tag = LUA_TTABLE;
  L->thread.top = 1;
  return 1;
}
/* Self-box resolver: given the VM's stack, return the Chan for the
 * channel box at stack[0] (the method self). */
static Chan *self_chan(lua_State *L) {
  /* Bound method: channel stashed in the called closure's upval slot. */
  T_Closure *cur = L->thread.cur;
  if (cur && cur->isC && cur->u.c.nup >= 1 && cur->u.c.upval)
    return (Chan *)(void *)cur->u.c.upval;
  TValue *self = &L->thread.stack[0];
  if (self->tag == LUA_TTABLE && self->u.tab)
    return box_chan(self->u.tab);
  /* Fall back: direct light-userdata channel (C-style chan.send(c, v)). */
  if (self->tag == LUA_TLIGHTUSERDATA)
    return (Chan *)self->u.ptr;
  return NULL;
}
static int is_bound_call(lua_State *L) {
  T_Closure *cur = L->thread.cur;
  return cur && cur->isC && cur->u.c.nup >= 1 && cur->u.c.upval;
}
static int chan_send(lua_State *L) {
  Chan *c = self_chan(L);
  if (!c) return 0;
  /* ch.send(v) -> v at [0];  chan.send(ch, v) -> v at [1]. */
  TValue v;
  int vi = is_bound_call(L) ? 0 : 1;
  if (vi < L->thread.top) v = L->thread.stack[vi];
  else setnilvalue(&v);
  pthread_mutex_lock(&c->m);
  /* Block (Go semantics) while the 64-slot ring is full instead of
   * silently dropping the value. */
  while (!c->closed && c->count >= 64)
    pthread_cond_wait(&c->cv, &c->m);
  if (!c->closed) {
    c->buf[c->tail] = v;
    c->tail = (c->tail + 1) & 63;
    c->count++;
    pthread_cond_broadcast(&c->cv);
  }
  pthread_mutex_unlock(&c->m);
  return 0;
}
static int chan_recv(lua_State *L) {
  Chan *c = self_chan(L);
  if (!c) {
    setnilvalue(&L->thread.stack[0]);
    L->thread.top = 1;
    return 1;
  }
  pthread_mutex_lock(&c->m);
  while (c->count == 0 && !c->closed)
    pthread_cond_wait(&c->cv, &c->m);
  TValue out;
  if (c->count > 0) {
    out = c->buf[c->head];
    c->head = (c->head + 1) & 63;
    c->count--;
    pthread_cond_broadcast(&c->cv);   /* wake a sender blocked on full */
  } else {
    setnilvalue(&out);
  }
  pthread_mutex_unlock(&c->m);
  L->thread.stack[0] = out;
  return 1;
}
static int chan_close(lua_State *L) {
  Chan *c = self_chan(L);
  if (!c) return 0;
  pthread_mutex_lock(&c->m);
  c->closed = 1;
  pthread_cond_broadcast(&c->cv);
  pthread_mutex_unlock(&c->m);
  return 0;
}

/* ---- sleep --------------------------------------------------------- */
static int coro_sleep(lua_State *L) {
  int ms = (int)L->thread.stack[0].u.n;
  if (ms > 0) {
    /* Clamp huge sleeps so a mis-written script can't hold a worker
     * thread (and heat the phone) for minutes.  60 s is plenty. */
    if (ms > 60000) ms = 60000;
    usleep((useconds_t)ms * 1000);
  }
  return 0;
}
static int coro_now(lua_State *L) {
  setnvalue(&L->thread.stack[0], 0); /* main goroutine id is 0 */
  return 1;
}

/* ---- global `go` (C side, mirrors OP_GOSPAWN) --------------------- */
static int global_go(lua_State *L) {
  /* L->thread.stack[0] = fn (closure) */
  if (L->thread.stack[0].tag != LUA_TFUNCTION) return 0;
  int nargs = L->thread.top - 1;
  if (nargs > 63) nargs = 63;
  pfk_go_spawn(L, L->thread.stack[0].u.cl, nargs);
  return 0;
}

/* ---- module init --------------------------------------------------- */
void luaopen_coro2(lua_State *L) {
  /* global `go` */
  {
    TValue key, val;
    T_String *s = intern_string(L, "go", 2);
    setstrvalue(&key, s);
    T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
    cl->isC = 1;
    cl->u.c.f = global_go;
    cl->u.c.nup = 0;
    cl->u.c.upval = NULL;
    setclvalue(&val, cl);
    table_set(L, L->gtable, &key, &val);
  }

  /* `coro` sub-module table with its own C fns */
  {
    T_Table *coro = new_table(L);
    set_cfunc_in_table(L, coro, "new_barrier", barrier_new);
    set_cfunc_in_table(L, coro, "barrier_hit", barrier_hit);
    set_cfunc_in_table(L, coro, "barrier_wait", barrier_wait);
    set_cfunc_in_table(L, coro, "sleep", coro_sleep);
    set_cfunc_in_table(L, coro, "now", coro_now);

    /* `chan` nested table with new/send/recv/close */
    T_Table *chan = new_table(L);
    /* We need to attach the real C fns; set_cfunc_in_table takes a
     * lua_CFunction.  Use it for each. */
    {
      TValue key, val;
      T_String *s;
      T_Closure *cl;

      s = intern_string(L, "new", 3); setstrvalue(&key, s);
      cl = (T_Closure *)malloc(sizeof(T_Closure)); cl->isC=1; cl->u.c.f=chan_new; cl->u.c.nup=0; setclvalue(&val, cl);
      table_set(L, chan, &key, &val);

      s = intern_string(L, "send", 4); setstrvalue(&key, s);
      cl = (T_Closure *)malloc(sizeof(T_Closure)); cl->isC=1; cl->u.c.f=chan_send; cl->u.c.nup=0; setclvalue(&val, cl);
      table_set(L, chan, &key, &val);

      s = intern_string(L, "recv", 4); setstrvalue(&key, s);
      cl = (T_Closure *)malloc(sizeof(T_Closure)); cl->isC=1; cl->u.c.f=chan_recv; cl->u.c.nup=0; setclvalue(&val, cl);
      table_set(L, chan, &key, &val);

      s = intern_string(L, "close", 5); setstrvalue(&key, s);
      cl = (T_Closure *)malloc(sizeof(T_Closure)); cl->isC=1; cl->u.c.f=chan_close; cl->u.c.nup=0; setclvalue(&val, cl);
      table_set(L, chan, &key, &val);
    }
    set_cfunc_in_table(L, coro, "chan", (lua_CFunction)chan_new); /* placeholder; real table below */
    /* Replace the placeholder with the real chan table: */
    {
      TValue key, val;
      T_String *s = intern_string(L, "chan", 4);
      setstrvalue(&key, s);
      settabvalue(&val, chan);
      table_set(L, coro, &key, &val);
    }

    TValue gkey, gval;
    T_String *gs = intern_string(L, "coro", 4);
    setstrvalue(&gkey, gs);
    settabvalue(&gval, coro);
    table_set(L, L->gtable, &gkey, &gval);
  }
}
