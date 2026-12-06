/* lai.c — PFK 2.0 AI / tiny-ML primitives.
 *
 *  `ai` module exposes pure-C tensor + MLP helpers:
 *
 *    t = ai.tensor(rows, cols)      -> double* as lightuserdata
 *    ai.set(t, r, c, v)
 *    ai.get(t, r, c)                -> v
 *    ai.matmul(a, b)                -> new tensor
 *    ai.linear(x, w, b)             -> x*w + b  (row vector)
 *    ai.relu(t)                    -> max(0, t)
 *    ai.sigmoid(t)
 *    ai.softmax(t)                 -> per-row
 *    ai.cross_entropy(logits, y)    -> scalar
 *    ai.free(t)
 *
 *  All tensors are row-major double arrays owned by the caller.  A
 *  small MLP training loop is left to PFK source; these primitives
 *  are the fast inner kernel.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static T_Table *new_table(lua_State *L) {
  T_Table *t = (T_Table *)calloc(1, sizeof(T_Table));
  t->array = (TValue *)calloc(1, sizeof(TValue));
  setnilvalue(&t->array[0]);
  t->hash = (T_Node *)calloc(8, sizeof(T_Node));
  t->nhsize = 8;
  t->metatable = NULL;
  return t;
}
static void set_cfunc(lua_State *L, T_Table *parent, const char *name, lua_CFunction f) {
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

/* ---- tensor -------------------------------------------------------- */
typedef struct {
  double *data;
  int rows, cols;
} Tensor;

static Tensor *tensor_new(int r, int c) {
  Tensor *t = (Tensor *)calloc(1, sizeof(Tensor));
  t->rows = r; t->cols = c;
  t->data = (double *)calloc((size_t)(r > 0 ? r : 1) * (c > 0 ? c : 1), sizeof(double));
  return t;
}

static int ai_tensor(lua_State *L) {
  int r = (int)L->thread.stack[0].u.n;
  int c = (int)L->thread.stack[1].u.n;
  Tensor *t = tensor_new(r, c);
  setpvalue(&L->thread.stack[0], t);
  L->thread.stack[0].tag = LUA_TLIGHTUSERDATA;
  return 1;
}
static int ai_free(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  if (t) { free(t->data); free(t); }
  return 0;
}
static int ai_set(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  int r = (int)L->thread.stack[1].u.n;
  int c = (int)L->thread.stack[2].u.n;
  double v = L->thread.stack[3].u.n;
  if (getenv("PFK_TRACE_AI"))
    fprintf(stderr, "  [ai_set] t=%p r=%d c=%d v=%g tag0=%d\n",
            (void*)t, r, c, v, L->thread.stack[0].tag);
  if (r >= 0 && c >= 0 && r < t->rows && c < t->cols)
    t->data[r * t->cols + c] = v;
  return 0;
}
static int ai_get(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  int r = (int)L->thread.stack[1].u.n;
  int c = (int)L->thread.stack[2].u.n;
  double v = (r >= 0 && c >= 0 && r < t->rows && c < t->cols) ? t->data[r * t->cols + c] : 0.0;
  if (getenv("PFK_TRACE_AI"))
    fprintf(stderr, "  [ai_get] t=%p r=%d c=%d v=%g tag0=%d\n",
            (void*)t, r, c, v, L->thread.stack[0].tag);
  setnvalue(&L->thread.stack[0], v);
  return 1;
}
static int ai_matmul(lua_State *L) {
  Tensor *a = (Tensor *)L->thread.stack[0].u.ptr;
  Tensor *b = (Tensor *)L->thread.stack[1].u.ptr;
  if (a->cols != b->rows) { setnvalue(&L->thread.stack[0], 0); return 1; }
  Tensor *o = tensor_new(a->rows, b->cols);
  for (int i = 0; i < o->rows; i++)
    for (int k = 0; k < a->cols; k++) {
      double aik = a->data[i * a->cols + k];
      if (aik == 0.0) continue;
      for (int j = 0; j < o->cols; j++)
        o->data[i * o->cols + j] += aik * b->data[k * b->cols + j];
    }
  setpvalue(&L->thread.stack[0], o);
  L->thread.stack[0].tag = LUA_TLIGHTUSERDATA;
  return 1;
}
static int ai_relu(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  for (int i = 0; i < t->rows * t->cols; i++)
    if (t->data[i] < 0.0) t->data[i] = 0.0;
  return 0;
}
static int ai_sigmoid(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  for (int i = 0; i < t->rows * t->cols; i++)
    t->data[i] = 1.0 / (1.0 + exp(-t->data[i]));
  return 0;
}
static int ai_softmax(lua_State *L) {
  Tensor *t = (Tensor *)L->thread.stack[0].u.ptr;
  for (int r = 0; r < t->rows; r++) {
    double m = -INFINITY;
    for (int c = 0; c < t->cols; c++) if (t->data[r * t->cols + c] > m) m = t->data[r * t->cols + c];
    double sum = 0.0;
    for (int c = 0; c < t->cols; c++) {
      t->data[r * t->cols + c] = exp(t->data[r * t->cols + c] - m);
      sum += t->data[r * t->cols + c];
    }
    if (sum > 0)
      for (int c = 0; c < t->cols; c++)
        t->data[r * t->cols + c] /= sum;
  }
  return 0;
}
static int ai_cross_entropy(lua_State *L) {
  Tensor *logits = (Tensor *)L->thread.stack[0].u.ptr;
  Tensor *y      = (Tensor *)L->thread.stack[1].u.ptr;
  double loss = 0.0;
  int n = logits->rows * logits->cols;
  /* softmax + NLL in one pass */
  for (int r = 0; r < logits->rows; r++) {
    double m = -INFINITY;
    for (int c = 0; c < logits->cols; c++) if (logits->data[r * logits->cols + c] > m) m = logits->data[r * logits->cols + c];
    double sum = 0.0;
    for (int c = 0; c < logits->cols; c++)
      sum += exp(logits->data[r * logits->cols + c] - m);
    for (int c = 0; c < logits->cols; c++) {
      double p = exp(logits->data[r * logits->cols + c] - m) / sum;
      if (p < 1e-12) p = 1e-12;
      int yc = (r * logits->cols + c) < n ? (int)y->data[r * y->cols + c] : 0;
      if (yc == c) loss -= log(p);
    }
  }
  setnvalue(&L->thread.stack[0], loss);
  return 1;
}

/* ---- module init --------------------------------------------------- */
void luaopen_ai(lua_State *L) {
  T_Table *ai = new_table(L);
  set_cfunc(L, ai, "tensor",        ai_tensor);
  set_cfunc(L, ai, "free",         ai_free);
  set_cfunc(L, ai, "set",          ai_set);
  set_cfunc(L, ai, "get",          ai_get);
  set_cfunc(L, ai, "matmul",       ai_matmul);
  set_cfunc(L, ai, "relu",         ai_relu);
  set_cfunc(L, ai, "sigmoid",      ai_sigmoid);
  set_cfunc(L, ai, "softmax",      ai_softmax);
  set_cfunc(L, ai, "cross_entropy", ai_cross_entropy);

  TValue key, val;
  T_String *s = intern_string(L, "ai", 2);
  setstrvalue(&key, s);
  settabvalue(&val, ai);
  table_set(L, L->gtable, &key, &val);
}
