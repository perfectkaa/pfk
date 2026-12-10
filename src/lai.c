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
 *
 *  Hardening (AUDIT I1-I4):
 *    - dimensions <= 0 (or non-integer / non-finite / overflow) are
 *      rejected with nil instead of allocating a mismatched buffer;
 *    - all indexing is size_t, allocations are NULL-checked and the
 *      element count is overflow-checked before calloc;
 *    - every ai_* entry validates tag == LUA_TLIGHTUSERDATA, non-NULL
 *      pointer and the Tensor magic (cleared on free), so use-after-free
 *      and double free turn into no-ops / nil instead of corruption;
 *    - get/set indices are bounds-checked (get -> nil, set -> no-op);
 *    - cross_entropy requires y->rows == logits->rows and either a
 *      rows x 1 class index or a rows x cols one-hot/soft label, with
 *      every read bounds-checked.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <stdint.h>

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
#define TENSOR_MAGIC 0x50464B54u /* "PFKT" */

typedef struct {
  double *data;
  int rows, cols;
  size_t nelem;        /* (size_t)rows * (size_t)cols, overflow-checked */
  unsigned int magic;  /* TENSOR_MAGIC while live, 0 after free */
} Tensor;

/* Allocate a rows x cols zeroed tensor, or NULL on any invalid shape,
 * element-count overflow, or allocation failure. (I1, I2) */
static Tensor *tensor_new(int r, int c) {
  if (r <= 0 || c <= 0) return NULL;
  if ((size_t)c > SIZE_MAX / sizeof(double) / (size_t)r) return NULL;
  size_t n = (size_t)r * (size_t)c;
  Tensor *t = (Tensor *)calloc(1, sizeof(Tensor));
  if (!t) return NULL;
  t->data = (double *)calloc(n, sizeof(double));
  if (!t->data) { free(t); return NULL; }
  t->rows = r; t->cols = c; t->nelem = n;
  t->magic = TENSOR_MAGIC;
  return t;
}

/* Validate the tensor argument at stack slot `idx`: it must have been
 * actually passed (idx < top), be lightuserdata, non-NULL, carry the
 * live magic and have a data buffer. Returns the Tensor or NULL. (I4) */
static Tensor *arg_tensor(lua_State *L, int idx) {
  if (idx < 0 || idx >= L->thread.top) return NULL;
  TValue *v = &L->thread.stack[idx];
  if (v->tag != LUA_TLIGHTUSERDATA || !v->u.ptr) return NULL;
  Tensor *t = (Tensor *)v->u.ptr;
  if (t->magic != TENSOR_MAGIC || !t->data) return NULL;
  return t;
}

/* Read an integer-valued dimension/index argument from slot `idx`.
 * Rejects missing slots, non-numbers, NaN/Inf and non-integers.
 * Range (positive / bounds) is enforced by the caller. */
static int arg_int(lua_State *L, int idx, int *out) {
  if (idx < 0 || idx >= L->thread.top) return 0;
  TValue *v = &L->thread.stack[idx];
  if (v->tag != LUA_TNUMBER) return 0;
  double d = v->u.n;
  if (!isfinite(d) || d != floor(d)) return 0;
  if (d < (double)INT_MIN || d > (double)INT_MAX) return 0;
  *out = (int)d;
  return 1;
}

static int ret_nil(lua_State *L) {
  setnilvalue(&L->thread.stack[0]);
  return 1;
}

static int ai_tensor(lua_State *L) {
  int r, c;
  if (!arg_int(L, 0, &r) || !arg_int(L, 1, &c)) return ret_nil(L);
  Tensor *t = tensor_new(r, c); /* rejects <=0 dims / overflow / OOM */
  if (!t) return ret_nil(L);
  setpvalue(&L->thread.stack[0], t);
  return 1;
}
static int ai_free(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return 0; /* invalid / already freed: no-op (no double free) */
  t->magic = 0;      /* clear magic first: stale handles now fail checks */
  t->rows = 0; t->cols = 0; t->nelem = 0;
  free(t->data);
  t->data = NULL;
  free(t);
  return 0;
}
static int ai_set(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return 0;
  int r, c;
  if (!arg_int(L, 1, &r) || !arg_int(L, 2, &c)) return 0;
  if (L->thread.top <= 3 || L->thread.stack[3].tag != LUA_TNUMBER) return 0;
  double v = L->thread.stack[3].u.n;
  if (getenv("PFK_TRACE_AI"))
    fprintf(stderr, "  [ai_set] t=%p r=%d c=%d v=%g tag0=%d\n",
            (void*)t, r, c, v, L->thread.stack[0].tag);
  if (r < 0 || c < 0 || r >= t->rows || c >= t->cols) return 0; /* OOB: no-op */
  t->data[(size_t)r * (size_t)t->cols + (size_t)c] = v;
  return 0;
}
static int ai_get(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return ret_nil(L);
  int r, c;
  if (!arg_int(L, 1, &r) || !arg_int(L, 2, &c)) return ret_nil(L);
  if (r < 0 || c < 0 || r >= t->rows || c >= t->cols) return ret_nil(L); /* OOB */
  double v = t->data[(size_t)r * (size_t)t->cols + (size_t)c];
  if (getenv("PFK_TRACE_AI"))
    fprintf(stderr, "  [ai_get] t=%p r=%d c=%d v=%g tag0=%d\n",
            (void*)t, r, c, v, L->thread.stack[0].tag);
  setnvalue(&L->thread.stack[0], v);
  return 1;
}
static int ai_matmul(lua_State *L) {
  Tensor *a = arg_tensor(L, 0);
  Tensor *b = arg_tensor(L, 1);
  if (!a || !b) return ret_nil(L);
  if (a->cols != b->rows) return ret_nil(L);
  Tensor *o = tensor_new(a->rows, b->cols);
  if (!o) return ret_nil(L);
  for (int i = 0; i < o->rows; i++)
    for (int k = 0; k < a->cols; k++) {
      double aik = a->data[(size_t)i * (size_t)a->cols + (size_t)k];
      if (aik == 0.0) continue;
      for (int j = 0; j < o->cols; j++)
        o->data[(size_t)i * (size_t)o->cols + (size_t)j] +=
          aik * b->data[(size_t)k * (size_t)b->cols + (size_t)j];
    }
  setpvalue(&L->thread.stack[0], o);
  return 1;
}
static int ai_relu(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return 0;
  for (size_t i = 0; i < t->nelem; i++)
    if (t->data[i] < 0.0) t->data[i] = 0.0;
  return 0;
}
static int ai_sigmoid(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return 0;
  for (size_t i = 0; i < t->nelem; i++)
    t->data[i] = 1.0 / (1.0 + exp(-t->data[i]));
  return 0;
}
static int ai_softmax(lua_State *L) {
  Tensor *t = arg_tensor(L, 0);
  if (!t) return 0;
  for (int r = 0; r < t->rows; r++) {
    size_t base = (size_t)r * (size_t)t->cols;
    double m = -INFINITY;
    for (int c = 0; c < t->cols; c++) if (t->data[base + (size_t)c] > m) m = t->data[base + (size_t)c];
    double sum = 0.0;
    for (int c = 0; c < t->cols; c++) {
      t->data[base + (size_t)c] = exp(t->data[base + (size_t)c] - m);
      sum += t->data[base + (size_t)c];
    }
    if (sum > 0)
      for (int c = 0; c < t->cols; c++)
        t->data[base + (size_t)c] /= sum;
  }
  return 0;
}
static int ai_cross_entropy(lua_State *L) {
  Tensor *logits = arg_tensor(L, 0);
  Tensor *y      = arg_tensor(L, 1);
  if (!logits || !y) return ret_nil(L);
  /* (I3) shapes must match: same row count, and y is either a
   * rows x 1 class index or a rows x cols one-hot/soft label. */
  if (y->rows != logits->rows) return ret_nil(L);
  if (y->cols != 1 && y->cols != logits->cols) return ret_nil(L);
  double loss = 0.0;
  for (int r = 0; r < logits->rows; r++) {
    size_t base = (size_t)r * (size_t)logits->cols;
    double m = -INFINITY;
    for (int c = 0; c < logits->cols; c++) if (logits->data[base + (size_t)c] > m) m = logits->data[base + (size_t)c];
    double sum = 0.0;
    for (int c = 0; c < logits->cols; c++)
      sum += exp(logits->data[base + (size_t)c] - m);
    if (!(sum > 0.0) || !isfinite(sum)) return ret_nil(L);
    if (y->cols == 1 && logits->cols != 1) {
      /* class-index-per-row form; index is bounds-checked. */
      double yd = y->data[(size_t)r]; /* y->cols == 1 */
      if (!isfinite(yd) || yd != floor(yd) || yd < 0.0 || yd >= (double)logits->cols)
        return ret_nil(L);
      double p = exp(logits->data[base + (size_t)(int)yd] - m) / sum;
      if (p < 1e-12) p = 1e-12;
      loss -= log(p);
    } else {
      /* one-hot / soft-label form: -sum_c y[r][c] * log p_c, with
       * c < y->cols == logits->cols so every read is in bounds. */
      size_t ybase = (size_t)r * (size_t)y->cols;
      for (int c = 0; c < logits->cols; c++) {
        double yv = y->data[ybase + (size_t)c];
        if (yv == 0.0) continue;
        double p = exp(logits->data[base + (size_t)c] - m) / sum;
        if (p < 1e-12) p = 1e-12;
        loss -= yv * log(p);
      }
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
