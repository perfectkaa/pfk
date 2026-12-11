/* lcore.h — internal object model of the PFK language (clean C implementation).
 *
 * INTERNAL header.  Embedding applications use include/lua.h.
 *
 * Design (register machine):
 *   - TValue tagged value.  Strings are interned (stable identity).
 *   - Tables = dense array part + open-addressing hash part.
 *   - Closures execute a flat Bytecode array with a small opcode set.
 *   - A recursive-descent compiler turns PFK source into Bytecode.
 */
#ifndef lcore_h
#define lcore_h

#if defined(__GNUC__) || defined(__clang__)
#define PFK_HOT __attribute__((hot))
#define PFK_ALWAYS_INLINE __attribute__((always_inline)) static inline
#define PFK_LIKELY(x) __builtin_expect((x),1)
#define PFK_UNLIKELY(x) __builtin_expect((x),0)
#else
#define PFK_HOT
#define PFK_ALWAYS_INLINE static inline
#define PFK_LIKELY(x) (x)
#define PFK_UNLIKELY(x) (x)
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <pthread.h>

#ifndef LUA_VERSION
#define LUA_VERSION "PFK 1.0"
#endif
#ifndef LUA_VERSION_NUM
#define LUA_VERSION_NUM 504
#endif

typedef struct lua_State lua_State;

/* type tags */
#define LUA_TNIL            0
#define LUA_TBOOLEAN        1
#define LUA_TLIGHTUSERDATA  2
#define LUA_TNUMBER         3
#define LUA_TSTRING         4
#define LUA_TTABLE          5
#define LUA_TFUNCTION       6
#define LUA_TUSERDATA       7
#define LUA_TTHREAD         8

typedef int       lua_Integer;
typedef unsigned  lua_Unsigned;
typedef double    lua_Number;

typedef void* (*lua_Alloc) (void *ud, void *ptr, size_t osize, size_t nsize);
typedef int   (*lua_CFunction)(lua_State *L);

/* ================= forward decls ================= */
typedef struct T_Table   T_Table;
typedef struct T_Closure T_Closure;
typedef struct T_Thread  T_Thread;
typedef struct T_String  T_String;

/* ================= string pool (interned) ================= */
struct T_String {
  unsigned int len;
  unsigned int hash;
  struct T_String *next;
  char data[];
};

/* ================= tagged value ================= */
typedef struct {
  int tag;            /* LUA_T* */
  union {
    double    n;
    int       b;
    T_String  *s;     /* interned string */
    T_Table   *tab;
    T_Closure *cl;
    T_Thread  *co;
    void      *ptr;
  } u;
} TValue;

typedef TValue *StkId;

static inline void setnilvalue (TValue *v){ v->tag=LUA_TNIL;  v->u.ptr=NULL; }
static inline void setnvalue   (TValue *v, lua_Number n){ v->tag=LUA_TNUMBER; v->u.n=n; }
static inline void setbvalue   (TValue *v, int b){ v->tag=LUA_TBOOLEAN; v->u.b=b; }
static inline void setstrvalue (TValue *v, T_String *s){ v->tag=LUA_TSTRING; v->u.s=s; }
static inline void settabvalue (TValue *v, T_Table *t){ v->tag=LUA_TTABLE; v->u.tab=t; }
static inline void setclvalue  (TValue *v, T_Closure *c){ v->tag=LUA_TFUNCTION; v->u.cl=c; }
static inline void setpvalue   (TValue *v, void *p){ v->tag=LUA_TLIGHTUSERDATA; v->u.ptr=p; }

static inline int isfalse(const TValue *v){
  return v->tag==LUA_TNIL || (v->tag==LUA_TBOOLEAN && !v->u.b);
}
static inline int isnil(const TValue *v){ return v->tag==LUA_TNIL; }

/* compare two values for == */
int values_equal(const TValue *a, const TValue *b);

/* ================= table ================= */
typedef struct T_Node {
  TValue key;
  TValue val;
} T_Node;

struct T_Table {
  TValue *array;          /* 1-based: slot i at array[i-1] */
  int nasize;
  T_Node *hash;
  int nhsize;             /* power of two */
  T_Table *metatable;
};

/* ================= bytecode ================= */
typedef unsigned int Bytecode;

typedef enum {
  OP_MOVE,      /* [A][B]      R(A)=R(B) */
  OP_LOADK,     /* [A][sBx]    R(A)=k[sBx] */
  OP_LOADI,     /* [A][sBx]    R(A)=integer sBx */
  OP_NIL,       /* [A][B]      R(A..A+B)=nil */
  OP_NOT,       /* [A][B]      R(A)=not R(B) */
  OP_LEN,       /* [A][B]      R(A)=len(R(B)) */
  OP_CONCAT,    /* [A][B][C]   R(A)=R(B)..R(C) */
  OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, OP_UNM,
  OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE,
  OP_JMP,       /* [sBx]       pc += sBx */
  OP_IF,        /* [A][sBx]    if R(A) jump */
  OP_IFEQ,      /* [A][B][sC]  if R(A)==R(B) jump */
  OP_IFLT,      /* [A][B][sC] */
  OP_IFLE,      /* [A][B][sC] */
  OP_FORPREP,   /* [A][B][C] */
  OP_FORLOOP,   /* [A][B][C] */
  OP_CALL,      /* [A][B][C]   R(A)=R(A)(R(A+1)..R(A+B)) */
  OP_TAILCALL,
  OP_RETURN,    /* [A][B]      return R(A..A+B) */
  OP_CLOSE,
  OP_GETTAB,    /* [A][B][C]   R(A)=R(B)[R(C)] */
  OP_SETTAB,    /* [A][B][C]   R(B)[R(A)]=R(C) */
  OP_GETG,      /* [A][sBx]    R(A)=G[k[A]] */
  OP_SETG,      /* [A][sBx]    G[k[A]]=R(sBx) */
  OP_NEWTABLE,
  OP_CLOSURE,   /* [A][sBx]    R(A)=closure(proto[sBx]) */
  OP_GOSPAWN,   /* [A][B][C]   spawn goroutine: run R(A) with R(A+1)..R(A+B); C=ignore result. R(A)=goroutine id */
  OP_GETUP,     /* [A][B]      R(A) = upvalue[B] */
  OP_SETUP,     /* [A][B]      upvalue[B] = R(A) */
  OP_NUM
} OpCode;

/* 32-bit instruction layout:
 *   ABC form:  op(8) a(8) b(9) c(9)
 *   ABx form:  op(8) a(8) sBx(14) [unused(2)]
 *
 * sBx is 14-bit unsigned (0..16383), stored in bits 16-29.
 * sC is 9-bit signed (-256..255), stored in bits 16-24 (high 9 bits of ABC).
 */
#define OP_GET_OPCODE(inst) ((int)((inst) & 0xFF))
#define OP_GET_A(inst)      ((int)(((inst) >> 8)  & 0xFF))
#define OP_GET_B(inst)      ((int)(((inst) >> 16) & 0x1FF))
#define OP_GET_C(inst)      ((int)(((inst) >> 25) & 0x1FF))
/* sBx: 14-bit unsigned in bits 16-29 (for ABx instructions) */
#define OP_GET_sBx(inst)    ((int)(((inst) >> 16) & 0x3FFF))  // 14-bit unsigned
/* sC: 9-bit signed in bits 16-24 (for ABC instructions with C operand) */
#define OP_GET_sC(inst)     (short)(int)(short)((int)((inst) >> 16) & 0x1FF)

#define MAKE_ABC(op,a,b,c)  ((Bytecode)(op)|((Bytecode)(a)<<8)|\
                             ((Bytecode)(b)<<16)|((Bytecode)(c)<<25))
#define MAKE_ABx(op,a,bx)   ((Bytecode)(op)|((Bytecode)(a)<<8)|((Bytecode)(bx)<<16))

/* constant pool entry */
typedef struct {
  int tag;     /* LUA_T* */
  union {
    double n;
    int    b;
    T_String *s;
  } u;
} Const;

/* function prototype */
typedef struct Proto {
  const char *name;
  Bytecode *code;
  int ncode;
  Const *k;
  int nconst;
  int linedefined;
  char **locnames;
  int nlocnames;
  /* --- per-function prototypes (closures/recursion) --- */
  int numparams;          /* params live at R(1..numparams); R(0)=callee */
  int is_vararg;
  struct Proto **protos;  /* nested functions, indexed by OP_CLOSURE sBx */
  int nprotos;
  int nupvals;            /* upvalue descriptors: */
  unsigned char *up_instack; /* 1 = enclosing frame register, 0 = enclosing upvalue */
  int *up_idx;
} Proto;

/* Upvalue cell.  While open it aliases an ABSOLUTE stack index of its
 * owner state (index, not pointer: the stack may be realloc'd); when
 * the owning frame returns it is closed and owns the value. */
typedef struct UpVal {
  struct lua_State *owner;
  int idx;
  int open;
  TValue val;
  struct UpVal *next;
} UpVal;

typedef struct T_Closure {
  unsigned char isC;
  union {
    struct { lua_CFunction f; int nup; TValue *upval; } c;
    struct { Proto *p; int nup; UpVal **upval; } l;
  } u;
} T_Closure;

typedef struct T_Thread {
  TValue *stack;
  int stacksize;
  int top;
  Bytecode *pc;
  T_Closure *cur;
  int status;        /* 0 running, 1 suspended, 2 normal, 3 dead */
  struct T_Thread *parent;
  char name[32];
} T_Thread;

/* ================= lua_State ================= */
typedef struct lua_State {
  T_Thread thread;
  T_Table *registry;
  T_Table *gtable;
  T_String **strpool;
  int strpoolsize;
  lua_Alloc allocf;
  void *ud;
  char errbuf[256];
  int inpcall;
  int pcalldepth;
  int hookmask;
  int hookcount;
  void (*hookfunc)(struct lua_State *);
  int noreturn;
  int errfunc;
  int errline;
  int nref;
  struct UpVal *openup;   /* open upvalues of this state, any order */
} lua_State;

#define top(L)     ((L)->thread.top)
#define base(L)    ((L)->thread.stack)
#define stack(L)   ((L)->thread.stack)

/* Reserved staging region for C calls.  C built-ins (lbaselib.c etc.)
 * read their arguments from the ABSOLUTE low slots [0..top) and write
 * results back to [0..nres).  To keep a chunk's live LOCAL registers from
 * colliding with that staging area, the top-level chunk runs with
 * reg_base = PFK_CSTAGE, so its locals occupy [PFK_CSTAGE .. PFK_CSTAGE+n).
 * C staging never reaches a local. */
#define PFK_CSTAGE 64

/* index resolution (defined in lstate.c) */
StkId index2adr(lua_State *L, int index);

/* table helpers (defined in ltable.c) */
void table_get(lua_State *L, T_Table *t, const TValue *key, TValue *result);
void table_set(lua_State *L, T_Table *t, const TValue *key, const TValue *val);
int  table_len(lua_State *L, const TValue *v);

/* Global shared-state mutex.  Protects the shared gtable/strpool that all
 * goroutine workers mutate concurrently (table grow via realloc + strpool
 * chaining).  Held around table_set + intern_string in lstate.c. */
extern pthread_mutex_t pfk_shared_state_lock;
extern volatile int pfk_pool_active;
#define PFK_LOCK() do { if (pfk_pool_active) pthread_mutex_lock(&pfk_shared_state_lock); } while(0)
#define PFK_UNLOCK() do { if (pfk_pool_active) pthread_mutex_unlock(&pfk_shared_state_lock); } while(0)

/* string helpers */
T_String *intern_string(lua_State *L, const char *s, unsigned int len);
int values_equal(const TValue *a, const TValue *b);

/* compile entry point (lcompile.c) */
int compile_push(lua_State *L, const char *src, size_t len, const char *name);

/* VM entry point (lvm.c) */
int lua_pcall(lua_State *L, int nargs, int nresults, int errfunc);
int lua_call (lua_State *L, int nargs, int nresults);

/* Error handling (lvm.c).  pfk_throw unwinds to the innermost pcall
 * (or the top-level lua_pcall); never returns. */
void pfk_throw(lua_State *L, const TValue *err) __attribute__((noreturn));
void pfk_throw_msg(lua_State *L, const char *msg) __attribute__((noreturn));
/* Protected call of staged f (stack[0]) with args stack[1..nargs]. */
int pfk_pcall_staged(lua_State *L, int nargs);
/* Compile source to a callable chunk closure without touching the
 * stack (lcompile.c).  Used by load/dofile/require. */
T_Closure *pfk_compile_closure(lua_State *L, const char *src, size_t len, const char *name);

/* Goroutine spawn helper (lvm.c): enqueue `fcl` + args (already staged
 * in the C-call staging region) on the shared M:N worker pool.  The
 * pool is created lazily on the first spawn — a program that never
 * calls `go` creates zero OS threads.  Pool size is PFK_GO_POOL_SIZE
 * (default 1 for phone/heat safety, capped at min(8, nproc)); idle
 * workers sleep PFK_GO_IDLE_SLEEP ms between jobs.  Returns a job
 * handle id (>=0) on success, or -1 if the queue is full. */
int pfk_go_spawn(lua_State *L, T_Closure *fcl, int nargs);

/* Signal all live goroutines to stop, drain the pool, join workers,
 * and free the pool.  Must be called before lua_close() to avoid
 * use-after-free on the shared gtable/strpool.  Defined in lvm.c. */
void pfk_go_shutdown(void);

/* Global flag set by pfk_go_shutdown(); checked by web.serve() and
 * other blocking C loops so they can exit before shared state is freed.
 * Defined in lvm.c. */
extern volatile int go_shutdown;
extern volatile int pfk_pool_active;

/* Run a C callback on the shared worker pool without spawning a new
 * OS thread.  Used by lweb.c to handle HTTP requests on the pool.
 * If the pool is not ready, the callback runs inline on the caller.
 * Defined in lvm.c. */
void pfk_go_run_on_worker(int (*run)(void *), void *arg);

/* standard library entry points */
void luaopen_base(lua_State *L);
void luaopen_string(lua_State *L);
void luaopen_math(lua_State *L);
void luaopen_table(lua_State *L);
void luaopen_os(lua_State *L);
void luaopen_io(lua_State *L);
void luaopen_coroutine(lua_State *L);
void luaopen_utf8(lua_State *L);
void luaopen_debug(lua_State *L);

/* PFK 2.0 additive modules */
void luaopen_coro2(lua_State *L);   /* `go`, `coro`, `chan` */
void luaopen_web(lua_State *L);     /* HTTP server module `web` */
void luaopen_ai(lua_State *L);      /* tensor/ML module `ai` */

#include "lua.h"

#endif
