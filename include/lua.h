/* ============================================================
 *  PFK - public C API of a clean, small, fast C implementation
 *  based on Lua 5.4 semantics.
 *
 *  This is the header an embedding application includes. It lets
 *  an app: create a PFK state, load/compile code, call functions,
 *  and register native C functions.
 *
 *  NOTE: the binary, CLI, docs and test files use the name PFK,
 *  but the public C API intentionally keeps the lua_ prefix so
 *  embedding code stays familiar and portable.
 * ============================================================ */
#ifndef pfk_lua_h
#define pfk_lua_h

#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- version ---------- */
#define PFK_VERSION_MAJOR   5
#define PFK_VERSION_MINOR   4
#define PFK_VERSION_RELEASE 0
#ifndef PFK_VERSION
#define PFK_VERSION "PFK 5.4"
#endif
#ifndef PFK_VERSION_NUM
#define PFK_VERSION_NUM    504
#endif
#define PFK_VERSION_RELEASE_NUM (PFK_VERSION_NUM*100 + PFK_VERSION_RELEASE)
#define PFK_COPYRIGHT "PFK clean C implementation - public domain"
#define PFK_AUTHORS "Sapiens AI"

/* compatibility aliases: keep the lua_* version macros available */
#ifndef LUA_VERSION_MAJOR
#define LUA_VERSION_MAJOR   PFK_VERSION_MAJOR
#endif
#ifndef LUA_VERSION_MINOR
#define LUA_VERSION_MINOR   PFK_VERSION_MINOR
#endif
#ifndef LUA_VERSION_RELEASE
#define LUA_VERSION_RELEASE PFK_VERSION_RELEASE
#endif
#ifndef LUA_VERSION
#define LUA_VERSION         PFK_VERSION
#endif
#ifndef LUA_VERSION_NUM
#define LUA_VERSION_NUM     PFK_VERSION_NUM
#endif
#ifndef LUA_VERSION_RELEASE_NUM
#define LUA_VERSION_RELEASE_NUM PFK_VERSION_RELEASE_NUM
#endif
#ifndef LUA_COPYRIGHT
#define LUA_COPYRIGHT       PFK_COPYRIGHT
#endif
#ifndef LUA_AUTHORS
#define LUA_AUTHORS         PFK_AUTHORS
#endif

/* ---------- object types ---------- */
#define LUA_TNIL            0
#define LUA_TBOOLEAN        1
#define LUA_TLIGHTUSERDATA 2
#define LUA_TNUMBER         3
#define LUA_TSTRING         4
#define LUA_TTABLE          5
#define LUA_TFUNCTION       6
#define LUA_TUSERDATA       7
#define LUA_TTHREAD         8

/* special constants */
#define LUA_MULTRET (-2)          /* multiple results */
#define LUA_NOREF   (-1)
#define LUA_REFNIL   0
#define LUA_MINSTACK 20

/* special registry index */
#define LUA_REGISTRYINDEX (-1000000)
#define LUA_RIDX_GLOBALS     2
#define LUA_RIDX_MAINTHREAD  3

/* ---------- primary types ---------- */
typedef struct lua_State lua_State;

typedef int        lua_Integer;   /* 32-bit on most builds */
typedef unsigned   lua_Unsigned;
typedef double     lua_Number;
typedef int        (*lua_CFunction)(lua_State *);
typedef void* (*lua_Alloc) (void *ud, void *ptr, size_t osize, size_t nsize);

/* PFK alias so new code can say pfk_State */
typedef lua_State pfk_State;

/* ---------- basic state manipulation ---------- */
lua_State *lua_newstate (lua_Alloc f, void *ud);
lua_State *luaL_newstate(void);   /* default allocator */
void       lua_close(lua_State *L);
lua_State *lua_newthread (lua_State *L);
void       lua_setcfunction (lua_State *L, lua_CFunction f);
lua_Alloc  lua_getallocf (lua_State *L, void **ud);
void       lua_setallocf (lua_State *L, lua_Alloc f, void *ud);

/* PFK-named wrappers (same behavior, new naming for new projects) */
pfk_State *pfk_newstate (lua_Alloc f, void *ud);
pfk_State *pfkL_newstate(void);
void       pfk_close(pfk_State *L);

/* ---------- stack manipulation ---------- */
void  lua_settop (lua_State *L, int index);
void  lua_pushvalue (lua_State *L, int index);
int   lua_gettop (lua_State *L);
void  lua_newtable (lua_State *L);
int   lua_getmetatable (lua_State *L, int objectindex);
int   lua_setmetatable (lua_State *L, int objectindex);
void  lua_pop (lua_State *L, int n);

/* ---------- value access / inspection ---------- */
int         lua_isnumber        (lua_State *L, int index);
int         lua_isstring        (lua_State *L, int index);
int         lua_isfunction      (lua_State *L, int index);
int         lua_istable        (lua_State *L, int index);
int         lua_islightuserdata (lua_State *L, int index);
int         lua_isnil          (lua_State *L, int index);
int         lua_isboolean      (lua_State *L, int index);
int         lua_isthread       (lua_State *L, int index);
int         lua_isuserdata     (lua_State *L, int index);
int         lua_type (lua_State *L, int index);
const char *lua_typename (lua_State *L, int t);

void  lua_pushnil      (lua_State *L);
void  lua_pushnumber   (lua_State *L, lua_Number n);
void  lua_pushinteger  (lua_State *L, lua_Integer n);
void  lua_pushboolean  (lua_State *L, int b);
void  lua_pushlightuserdata (lua_State *L, void *p);
void  lua_pushthread   (lua_State *L);
void  lua_pushlstring  (lua_State *L, const char *s, size_t len);
const char *lua_pushstring (lua_State *L, const char *s);

lua_Number  lua_tonumber      (lua_State *L, int index);
lua_Integer lua_tointegerx    (lua_State *L, int index, int *isnum);
int         lua_toboolean     (lua_State *L, int index);
size_t      lua_rawlen        (lua_State *L, int index);
int         lua_isinteger     (lua_State *L, int index);
void      *lua_touserdata    (lua_State *L, int index);

/* ---------- generic access (with metamethods) ---------- */
void lua_getfield   (lua_State *L, int index, const char *k);
void lua_setfield   (lua_State *L, int index, const char *k);
void lua_geti       (lua_State *L, int index, lua_Integer n);
void lua_seti       (lua_State *L, int index, lua_Integer n);
void lua_gettable   (lua_State *L, int index);
void lua_settable   (lua_State *L, int index);

/* ---------- raw table access (no metamethods) ---------- */
void lua_rawgeti  (lua_State *L, int index, lua_Integer n);
void lua_rawseti  (lua_State *L, int index, lua_Integer n);
void lua_rawget   (lua_State *L, int index);
void lua_rawset   (lua_State *L, int index);
int  lua_next     (lua_State *L, int index);

/* ---------- metatables ---------- */
void lua_rawgetp (lua_State *L, int index, const void *p);
void lua_rawsetp (lua_State *L, int index, const void *p);

/* ---------- coroutines ---------- */
int lua_resume (lua_State *L, lua_State *from, int narg, int *nret);
int lua_yield  (lua_State *L, int nresults);

/* ---------- loading / calling ---------- */
int  lua_load (lua_State *L, int (*reader) (lua_State *L, void *ud),
               void *data, const char *chunkname, const char *mode);
int  lua_pcall (lua_State *L, int nargs, int nresults, int errfunc);
int  lua_call   (lua_State *L, int nargs, int nresults);
int  lua_closethread (lua_State *L, lua_State *from);
void lua_resetthread (lua_State *L);

/* PFK helper: load & run a file, returns 0 on success */
int pfk_dofile(lua_State *L, const char *filename);

/* error handling */
void lua_error (lua_State *L);
int  lua_sethook (lua_State *L, void (*func)(lua_State *L), int mask, int count);

/* ---------- debugging ---------- */
typedef struct lua_Debug lua_Debug;
struct lua_Debug {
  int event;
  const char *name;
  const char *namewhat;
  const char *what;
  const char *source;
  int currentline;
  int isisthread;
  int linedefined;
  int lastlinedefined;
  char short_src[64];
  int nargs;
  int nparams;
  int i_ci;
};

int         lua_getstack (lua_State *L, int level, lua_Debug *ar);
const char *lua_getinfo  (lua_State *L, const char *what, lua_Debug *ar);

/* ---------- garbage collection ---------- */
#define LUA_GCSTOP        0
#define LUA_GCSTART       1
#define LUA_GCCOLLECT     2
#define LUA_GCCOUNT       3
#define LUA_GCCOUNTB      4
#define LUA_GCSTEP        5
#define LUA_GCSETPAUSE    6
#define LUA_GCSETSTEPMUL  7
#define LUA_GCISFULLGC    8
#define LUA_GCINC         9

void  lua_gc (lua_State *L, int what, int data);

/* ---------- misc ---------- */
int     lua_status (lua_State *L);
int     lua_getmetafield (lua_State *L, int objectindex, const char *e);
void    lua_setupvalue (lua_State *L, int idx);
const char *lua_tostring (lua_State *L, int index);
int     lua_tocfunction (lua_State *L, int index);
void   lua_arith (lua_State *L, int op);
int    lua_compare (lua_State *L, int index1, int index2, int op);
void   lua_concat (lua_State *L, int n);
void   lua_len    (lua_State *L, int index);

/* ---------- reference mechanism ---------- */
int    lua_ref   (lua_State *L, int t);
void   lua_unref (lua_State *L, int t, int ref);

/* ---------- lstate / luaL convenience ---------- */
void       lua_setcfunction (lua_State *L, lua_CFunction f);

/* ---------- PFK simplified helpers ----------
 *  These are thin wrappers that let embedders do the common
 *  "load file + pcall" pattern in one call.
 */
int  pfk_register_cfunction (lua_State *L, const char *name, lua_CFunction fn);
int  pfk_call_string      (lua_State *L, const char *code, int nresults);
void lua_pushcfunction_stub(lua_State *L, lua_CFunction fn);

#ifdef __cplusplus
}
#endif

#endif /* pfk_lua_h */
