/* lmathlib.c — math standard library.
 *
 *  Provides: abs, ceil, floor, sqrt, sin, cos, tan, asin, acos,
 *            atan, atan2, exp, log, log10, pow, mod, fmod,
 *            max, min, random, randomseed, huge, inf, pi.
 */
#include "lcore.h"
#include "lua.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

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

static void set_num_in_table(lua_State *L, T_Table *parent, const char *name, double v) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  setnvalue(&val, v);
  table_set(L, parent, &key, &val);
}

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
    t->hash = (T_Node *)calloc(16, sizeof(T_Node));
    t->nhsize = 16;
    t->metatable = NULL;
    settabvalue(&val, t);
    table_set(L, L->gtable, &key, &val);
    return t;
  }
  return val.u.tab;
}

/* 1-arg math funcs.  m_abs is extern so lbaselib.c can register a
 * top-level `abs` alias; the others stay file-local. */
int m_abs(lua_State *L);
static int m_ceil(lua_State *L);
static int m_floor(lua_State *L);
static int m_sqrt(lua_State *L);
static int m_sin(lua_State *L);
static int m_cos(lua_State *L);
static int m_tan(lua_State *L);
static int m_asin(lua_State *L);
static int m_acos(lua_State *L);
static int m_exp(lua_State *L);
static int m_log(lua_State *L);
static int m_log10(lua_State *L);
static int m_tanh(lua_State *L);
static int m_sinh(lua_State *L);
static int m_cosh(lua_State *L);

int m_abs(lua_State *L) {
  StkId p = stack(L);
  double v = p->tag == LUA_TNUMBER ? p->u.n : 0;
  top(L) = 0;
  setnvalue(stack(L), fabs(v));
  return 1;
}
#define MATH1(func, cfunc) \
static int func(lua_State *L) { \
  StkId p = stack(L); \
  double v = p->tag == LUA_TNUMBER ? p->u.n : 0; \
  top(L) = 0; \
  setnvalue(stack(L), cfunc(v)); \
  return 1; \
}

MATH1(m_ceil, ceil)
MATH1(m_floor, floor)
MATH1(m_sqrt, sqrt)
MATH1(m_sin, sin)
MATH1(m_cos, cos)
MATH1(m_tan, tan)
MATH1(m_asin, asin)
MATH1(m_acos, acos)
MATH1(m_exp, exp)
MATH1(m_log, log)
MATH1(m_log10, log10)
MATH1(m_tanh, tanh)
MATH1(m_sinh, sinh)
MATH1(m_cosh, cosh)

/* 2-arg math funcs */
static int m_atan2(lua_State *L) {
  double y = stack(L)->u.n;
  double x = (stack(L)+1)->u.n;
  top(L) = 0;
  setnvalue(stack(L), atan2(y, x));
  return 1;
}

static int m_mod(lua_State *L) {
  double a = stack(L)->u.n;
  double b = (stack(L)+1)->u.n;
  double r = fmod(a, b);
  /* Lua mod: same sign as b */
  if ((r != 0) && ((r < 0) != (b < 0))) r += b;
  top(L) = 0;
  setnvalue(stack(L), r);
  return 1;
}

static int m_pow(lua_State *L) {
  double a = stack(L)->u.n;
  double b = (stack(L)+1)->u.n;
  top(L) = 0;
  setnvalue(stack(L), pow(a, b));
  return 1;
}

static int m_fmod(lua_State *L) {
  double a = stack(L)->u.n;
  double b = (stack(L)+1)->u.n;
  top(L) = 0;
  setnvalue(stack(L), fmod(a, b));
  return 1;
}

static int m_max(lua_State *L) {
  double mx = stack(L)->u.n;
  for (int i = 1; i < top(L); i++) {
    double v = (stack(L)+i)->u.n;
    if (v > mx) mx = v;
  }
  top(L) = 0;
  setnvalue(stack(L), mx);
  return 1;
}

static int m_min(lua_State *L) {
  double mn = stack(L)->u.n;
  for (int i = 1; i < top(L); i++) {
    double v = (stack(L)+i)->u.n;
    if (v < mn) mn = v;
  }
  top(L) = 0;
  setnvalue(stack(L), mn);
  return 1;
}

static int m_random(lua_State *L) {
  if (top(L) == 0) {
    double v = (double)rand() / RAND_MAX;
    top(L) = 0;
    setnvalue(stack(L), v);
    return 1;
  }
  int n = (int)(stack(L)->u.n);
  if (n < 1) n = 1;
  int v = rand() % n;
  top(L) = 0;
  setnvalue(stack(L), v);
  return 1;
}

static int m_randomseed(lua_State *L) {
  srand((unsigned int)(stack(L)->u.n));
  top(L) = 0;
  return 0;
}


int m_deg(lua_State *L){double v=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;top(L)=0;setnvalue(stack(L),v*180.0/M_PI);top(L)=1;return 1;}
int m_rad(lua_State *L){double v=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;top(L)=0;setnvalue(stack(L),v*M_PI/180.0);top(L)=1;return 1;}
int m_clamp(lua_State *L){
 double v=(top(L)>=1&&stack(L)[0].tag==LUA_TNUMBER)?stack(L)[0].u.n:0;
 double lo=(top(L)>=2&&stack(L)[1].tag==LUA_TNUMBER)?stack(L)[1].u.n:(-1e30);
 double hi=(top(L)>=3&&stack(L)[2].tag==LUA_TNUMBER)?stack(L)[2].u.n:(1e30);
 if(v<lo)v=lo; if(v>hi)v=hi;
 top(L)=0; setnvalue(stack(L),v); top(L)=1; return 1;
}
int m_gcd(lua_State *L){
 double a=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;
 double b=(top(L)>=2&&stack(L)[1].tag==LUA_TNUMBER)?stack(L)[1].u.n:0;
 long long aa=a<0?-(long long)a:(long long)a, bb=b<0?-(long long)b:(long long)b;
 while(bb){ long long t=aa%bb; aa=bb; bb=t; }
 top(L)=0; setnvalue(stack(L),(lua_Number)aa); top(L)=1; return 1;
}
int m_lcm(lua_State *L){
 double a=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;
 double b=(top(L)>=2&&stack(L)[1].tag==LUA_TNUMBER)?stack(L)[1].u.n:0;
 long long aa=a<0?-(long long)a:(long long)a, bb=b<0?-(long long)b:(long long)b;
 long long g=aa; if(bb){ while(bb){ long long t=aa%bb; aa=bb; bb=t; } g=aa; }
 double r=0; if(g) r=((double)(((a<0?-(long long)a:(long long)a)/g)))*((b<0?-(long long)b:(long long)b));
 top(L)=0; setnvalue(stack(L),r); top(L)=1; return 1;
}
int m_isinteger(lua_State *L){
 double v=(top(L)>=1&&stack(L)->tag==LUA_TNUMBER)?stack(L)->u.n:0;
 int ok=(v>=-2147483648.0&&v<=2147483647.0&&v==(double)(long long)v);
 top(L)=0; setbvalue(stack(L),ok); top(L)=1; return 1;
}
static double argnum(lua_State *L, int i){ return (top(L)>i && stack(L)[i].tag==LUA_TNUMBER) ? stack(L)[i].u.n : 0; }
int m_lerp(lua_State *L){ double a=argnum(L,0), b=argnum(L,1), t=argnum(L,2); top(L)=0; setnvalue(stack(L), a+(b-a)*t); top(L)=1; return 1; }
int m_dist(lua_State *L){ double x1=argnum(L,0), y1=argnum(L,1), x2=argnum(L,2), y2=argnum(L,3); double dx=x2-x1, dy=y2-y1; top(L)=0; setnvalue(stack(L), sqrt(dx*dx+dy*dy)); top(L)=1; return 1; }
int m_sign(lua_State *L){ double v=argnum(L,0); top(L)=0; setnvalue(stack(L),(lua_Number)((v>0)-(v<0))); top(L)=1; return 1; }
int m_round(lua_State *L){ double v=argnum(L,0); int d=(top(L)>=2&&stack(L)[1].tag==LUA_TNUMBER)?(int)stack(L)[1].u.n:0; double f=pow(10.0,(double)d); top(L)=0; setnvalue(stack(L), floor(v*f+0.5)/f); top(L)=1; return 1; }
void luaopen_math(lua_State *L) {
  T_Table *lib = get_subtable(L, "math");
  set_cfunc_in_table(L, lib, "abs", m_abs);
  set_cfunc_in_table(L, lib, "ceil", m_ceil);
  set_cfunc_in_table(L, lib, "floor", m_floor);
  set_cfunc_in_table(L, lib, "sqrt", m_sqrt);
  set_cfunc_in_table(L, lib, "sin", m_sin);
  set_cfunc_in_table(L, lib, "cos", m_cos);
  set_cfunc_in_table(L, lib, "tan", m_tan);
  set_cfunc_in_table(L, lib, "asin", m_asin);
  set_cfunc_in_table(L, lib, "acos", m_acos);
  set_cfunc_in_table(L, lib, "atan", m_atan2);
  set_cfunc_in_table(L, lib, "atan2", m_atan2);
  set_cfunc_in_table(L, lib, "exp", m_exp);
  set_cfunc_in_table(L, lib, "log", m_log);
  set_cfunc_in_table(L, lib, "log10", m_log10);
  set_cfunc_in_table(L, lib, "pow", m_pow);
  set_cfunc_in_table(L, lib, "mod", m_mod);
  set_cfunc_in_table(L, lib, "fmod", m_fmod);
  set_cfunc_in_table(L, lib, "max", m_max);
  set_cfunc_in_table(L, lib, "min", m_min);
  set_cfunc_in_table(L, lib, "random", m_random);
  set_cfunc_in_table(L, lib, "randomseed", m_randomseed);
  set_cfunc_in_table(L, lib, "deg", m_deg);
  set_cfunc_in_table(L, lib, "rad", m_rad);
  set_cfunc_in_table(L, lib, "clamp", m_clamp);
  set_cfunc_in_table(L, lib, "gcd", m_gcd);
  set_cfunc_in_table(L, lib, "lcm", m_lcm);
  set_cfunc_in_table(L, lib, "isinteger", m_isinteger);
  set_cfunc_in_table(L, lib, "lerp", m_lerp);
  set_cfunc_in_table(L, lib, "dist", m_dist);
  set_cfunc_in_table(L, lib, "sign", m_sign);
  set_cfunc_in_table(L, lib, "round", m_round);
  set_num_in_table(L, lib, "pi", M_PI);
  set_num_in_table(L, lib, "huge", INFINITY);
  set_num_in_table(L, lib, "inf", INFINITY);
  set_num_in_table(L, lib, "tau", 2*M_PI);
}
