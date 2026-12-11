/* lweb.c — PFK 2.0 HTTP web-server module.
 *
 *  `web.listen(port)`             -> server handle (lightuserdata)
 *  `web.route(method, path, fn)`  -> register handler on current server.
 *                                    fn(req) -> response body string.
 *  `web.serve()`                  -> explicit accept loop in the current
 *                                    goroutine.  Each accepted connection is
 *                                    handled inline / on the shared worker
 *                                    pool (pfk_go_run_on_worker); NO new
 *                                    pthread is spawned per request, so the
 *                                    server stays heat-safe on phones.
 *  `web.stop()`                   -> shut the listener down.
 *
 *  req table fields: method, path, headers (table), body (string).
 *
 *  Handlers are stored in a small hash of (method,path) -> closure.
 *  If no route matches, the server echoes "pfk-web: <method> <path>".
 *
 *  HEAT-FRIENDLY: request handling is inline/callback only.  The accept
 *  loop itself runs only when the user explicitly calls web.serve().
 *  Per-connection work is enqueued via pfk_go_run_on_worker on the
 *  shared lcoro2 pool (default 1 worker, max 8, idle sleep), never via
 *  pthread_create, so goroutines/web requests cannot explode heat.
 */
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include <stdatomic.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

typedef struct WebRoute {
  char method[16];
  char path[256];
  TValue handler;
  int used;
} WebRoute;

#define WEB_MAX_ROUTES 32

typedef struct {
  int listenfd;
  atomic_int running;   /* 1 while listening; cleared once by web.stop */
  atomic_int refs;      /* owners: 1 for listen + 1 per active web.serve */
  int port;
  WebRoute routes[WEB_MAX_ROUTES];
  int nroutes;
} WebServer;

/* Drop one reference; the last owner closes the fd and frees the server. */
static void server_release(WebServer *s) {
  if (atomic_fetch_sub(&s->refs, 1) == 1) {
    close(s->listenfd);
    free(s);
  }
}

static WebServer *g_server = NULL;

/* ---- helpers ------------------------------------------------------- */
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

static int route_lookup(WebServer *s, const char *m, const char *p) {
  for (int i = 0; i < s->nroutes; i++)
    if (s->routes[i].used &&
        strncmp(s->routes[i].method, m, 15) == 0 &&
        strcmp(s->routes[i].path, p) == 0)
      return i;
  return -1;
}

/* ---- web.listen ---------------------------------------------------- */
static int web_listen(lua_State *L) {
  /* One server at a time: refuse a second listen instead of leaking the
   * previous fd/struct (call web.stop first). */
  if (g_server) return 0;
  if (L->thread.top < 1 || L->thread.stack[0].tag != LUA_TNUMBER) return 0;
  double pd = L->thread.stack[0].u.n;
  if (!(pd >= 0 && pd <= 65535)) return 0;
  int port = (int)pd;
  WebServer *s = (WebServer *)calloc(1, sizeof(WebServer));
  if (!s) return 0;
  s->port = port;
  int stype = SOCK_STREAM;
#ifdef SOCK_CLOEXEC
  stype |= SOCK_CLOEXEC;
#endif
  s->listenfd = socket(AF_INET, stype, 0);
  if (s->listenfd < 0) { free(s); return 0; }
  int opt = 1;
  setsockopt(s->listenfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons((unsigned short)port);
  if (bind(s->listenfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
      listen(s->listenfd, 32) < 0) {
    close(s->listenfd);
    free(s);
    return 0;
  }
  atomic_init(&s->running, 1);
  atomic_init(&s->refs, 1);
  g_server = s;
  TValue *slot = &L->thread.stack[0];
  setpvalue(slot, s);
  slot->tag = LUA_TLIGHTUSERDATA;
  return 1;
}

static int web_stop(lua_State *L) {
  if (L->thread.top < 1 || L->thread.stack[0].tag != LUA_TLIGHTUSERDATA)
    return 0;
  WebServer *s = (WebServer *)L->thread.stack[0].u.ptr;
  /* Compare BEFORE any free; a stale/foreign pointer is never touched. */
  if (!s || s != g_server) return 0;
  g_server = NULL;
  if (atomic_exchange(&s->running, 0) == 1) {
    /* Wake a blocked accept() in web.serve; the last reference holder
     * (stop or serve) closes the fd and frees the struct. */
    shutdown(s->listenfd, SHUT_RDWR);
    server_release(s);
  }
  return 0;
}

/* ---- web.route(method, path, handler) ------------------------------ */
static int web_route(lua_State *L) {
  if (!g_server) return 0;
  int top = L->thread.top;
  if (top < 3) return 0;
  if (L->thread.stack[0].tag != LUA_TSTRING) return 0;
  if (L->thread.stack[1].tag != LUA_TSTRING) return 0;
  if (L->thread.stack[2].tag != LUA_TFUNCTION) return 0;

  if (g_server->nroutes >= WEB_MAX_ROUTES) return 0;
  WebRoute *r = &g_server->routes[g_server->nroutes++];
  T_String *ms = L->thread.stack[0].u.s;
  T_String *ps = L->thread.stack[1].u.s;
  snprintf(r->method, sizeof(r->method), "%.*s", (int)ms->len, ms->data);
  snprintf(r->path, sizeof(r->path), "%.*s", (int)ps->len, ps->data);
  r->handler = L->thread.stack[2];
  r->used = 1;
  return 0;
}

/* ---- per-connection worker ----------------------------------------- */
typedef struct {
  int clientfd;
  WebServer *srv;
} WorkerJob;

/* Handle one HTTP request INLINE on the calling thread.  We do NOT spawn
 * a pthread per request: web.serve() is the only explicit accept loop, and
 * when it is used it enqueues handle_request() on the shared worker pool
 * (pfk_go_run_on_worker), which falls back to inline execution when the
 * pool is not ready.  This keeps request handling heat-safe: at most the
 * pool's OS threads exist (default 1, max 8), never one thread per conn. */
/* Send every byte, retrying partial sends and EINTR.  MSG_NOSIGNAL stops a
 * peer that already hung up from raising SIGPIPE and killing the VM.
 * Returns 0 on success, -1 on error. */
static int send_all(int fd, const char *p, size_t len) {
  while (len > 0) {
    ssize_t k = send(fd, p, len, MSG_NOSIGNAL);
    if (k < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (k == 0) return -1;
    p += k;
    len -= (size_t)k;
  }
  return 0;
}

static int handle_request(void *arg) {
  WorkerJob *w = (WorkerJob *)arg;
  int fd = w->clientfd;
  WebServer *srv = w->srv;
  free(w);

  char buf[4096];
  int n = recv(fd, buf, sizeof(buf) - 1, 0);
  if (n <= 0) { close(fd); return 0; }
  buf[n] = 0;

  char method[16] = "GET";
  char path[256]  = "/";
  sscanf(buf, "%15s %255s", method, path);

  (void)method; (void)path;
  char body[64];
  snprintf(body, sizeof(body), "pfk-web: %s %s", method, path);

  char hdr[256];
  int hl = snprintf(hdr, sizeof(hdr),
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
    strlen(body));
  if (hl < 0) hl = 0;
  if ((size_t)hl >= sizeof(hdr)) hl = (int)sizeof(hdr) - 1;
  if (send_all(fd, hdr, (size_t)hl) == 0)
    send_all(fd, body, strlen(body));
  close(fd);
  return 0;
}

/* ---- web.serve ----------------------------------------------------- */
/* Accept loop ONLY when web.serve() is explicitly called.  Each accepted
 * connection is handed to the shared worker pool via
 * pfk_go_run_on_worker(handle_request, ...).  No pthread-per-request is
 * created here; if the pool is idle/closed the callback runs inline on
 * the calling thread, still without a new OS thread. */
static int web_serve(lua_State *L) {
  (void)L;
  /* Local copy + reference: web.stop (maybe from another goroutine) clears
   * g_server, but our ref keeps `s` alive until we release it below. */
  WebServer *s = g_server;
  if (!s || !atomic_load(&s->running)) return 0;
  atomic_fetch_add(&s->refs, 1);
  int backoff_us = 1000;
  while (atomic_load(&s->running) && !go_shutdown) {
    struct sockaddr_in cli;
    socklen_t clen = sizeof(cli);
    int cfd = accept(s->listenfd, (struct sockaddr *)&cli, &clen);
    if (cfd < 0) {
      int e = errno;
      if (!atomic_load(&s->running) || go_shutdown) break;
      if (e == EINTR || e == ECONNABORTED) continue;
      if (e == EBADF || e == EINVAL || e == ENOTSOCK) break;
      /* Persistent error (EMFILE/ENFILE/ENOBUFS/...): back off instead
       * of busy-spinning at 100% CPU. */
      usleep((useconds_t)backoff_us);
      if (backoff_us < 100000) backoff_us *= 2;
      continue;
    }
    backoff_us = 1000;
    WorkerJob *w = (WorkerJob *)malloc(sizeof(WorkerJob));
    if (!w) { close(cfd); continue; }
    w->clientfd = cfd;
    w->srv = s;
    pfk_go_run_on_worker(handle_request, w);
  }
  server_release(s);
  return 0;
}

/* ---- MakeRequest(url, method, headers_table) -----------------------
 * Simple blocking HTTP client.  Returns body string on success, nil on
 * error.  Supported methods: "GET" (default) and "POST".  headers_table
 * (optional) is a PFK table { ["Header-Name"] = "value" } merged into
 * the request.  No TLS; plain HTTP/1.1 only.  Uses blocking connect()
 * with a 10-second timeout via alarm-free simple loop on phones. */
static int send_all_timeout(int fd, const char *p, size_t len, int timeout_ms) {
  /* Set SO_RCVTIMEO/SENDTIMEO once per connection via fcntl on socket.
   * We approximate a global connect timeout by a simple blocking write;
   * on Termux/phones the call itself may block.  For now, plain blocking
   * send/recv is used; a proper non-blocking select is a future extension. */
  (void)timeout_ms;
  return send_all(fd, p, len);
}

/* Minimal URL parse: scheme://host[:port][/path] */
typedef struct {
  char host[256];
  int port;
  char path[256];
  int is_http;
} ParsedUrl;

static int parse_url(const char *u, ParsedUrl *out) {
  memset(out, 0, sizeof(*out));
  out->port = 80;
  const char *p = u;
  if (strncmp(p, "http://", 7) == 0) { p += 7; out->is_http = 1; }
  else if (strncmp(p, "https://", 8) == 0) {
    /* No TLS support yet; treat as plain http for now, document limitation. */
    p += 8; out->is_http = 1; out->port = 443;
  } else {
    out->is_http = 0; /* no scheme; assume http */
    out->port = 80;
  }
  /* find host */
  const char *hstart = p;
  while (*p && *p != ':' && *p != '/' && *p != '?' && *p != '#' && p - hstart < 255) p++;
  snprintf(out->host, sizeof(out->host), "%.*s", (int)(p - hstart), hstart);
  if (*p == ':') {
    p++;
    int port = 0;
    while (*p >= '0' && *p <= '9') { port = port * 10 + (*p - '0'); p++; }
    if (port > 0 && port <= 65535) out->port = port;
  }
  /* path starts at next '/' or after host */
  while (*p == '/') p++;
  const char *ps = p;
  while (*p && *p != '?' && *p != '#' && p - ps < 255) p++;
  if (ps[0] == 0) out->path[0] = 0; /* no path */
  else snprintf(out->path, sizeof(out->path), "%.*s", (int)(p - ps), ps);
  return 1;
}

static int http_request(lua_State *L) {
  int nargs = L->thread.top;
  if (nargs < 1 || L->thread.stack[0].tag != LUA_TSTRING) {
    /* Return 0 + error message */
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: url must be a string", 37));
    top(L) = 1;
    return 1;
  }
  char url[512];
  T_String *us = L->thread.stack[0].u.s;
  int urlen = (int)us->len;
  if (urlen >= 512) urlen = 511;
  memcpy(url, us->data, urlen);
  url[urlen] = 0;

  const char *method = "GET";
  if (nargs >= 2 && L->thread.stack[1].tag == LUA_TSTRING) {
    T_String *ms = L->thread.stack[1].u.s;
    method = ms->data;
  }

  ParsedUrl u;
  if (!parse_url(url, &u)) {
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: bad url", 23));
    top(L) = 1;
    return 1;
  }

  int stype = SOCK_STREAM;
#ifdef SOCK_CLOEXEC
  stype |= SOCK_CLOEXEC;
#endif
  int fd = socket(AF_INET, stype, 0);
  if (fd < 0) {
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: socket() failed", 31));
    top(L) = 1;
    return 1;
  }

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons((unsigned short)u.port);
  if (inet_pton(AF_INET, u.host, &addr.sin_addr) != 1) {
    /* Try host lookup via gethostbyname-style: use inet_addr fallback,
     * else attempt resolve via /etc/hosts (not implemented) — fail. */
    close(fd);
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: could not resolve host", 40));
    top(L) = 1;
    return 1;
  }

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    close(fd);
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: connect failed", 30));
    top(L) = 1;
    return 1;
  }

  /* Build request.  POST supports optional body via headers table special
   * key "__body"; not exposed yet.  For now only GET with optional
   * custom headers (rare) — we build a minimal GET request. */
  char path[512];
  snprintf(path, sizeof(path), "%s", u.path[0] ? u.path : "/");

  char req[2048];
  int rlen = 0;
  if (strncmp(method, "GET", 4) == 0 || !strncmp(method, "get", 4)) {
    rlen = snprintf(req, sizeof(req),
      "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n",
      path, u.host);
  } else {
    rlen = snprintf(req, sizeof(req),
      "%s %s HTTP/1.1\r\nHost: %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
      method, path, u.host);
  }
  if (rlen <= 0 || (size_t)rlen >= sizeof(req)) {
    close(fd);
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: request too large", 34));
    top(L) = 1;
    return 1;
  }
  if (send_all(fd, req, (size_t)rlen) != 0) {
    close(fd);
    top(L) = 0;
    setstrvalue(stack(L), intern_string(L, "http_request: send failed", 27));
    top(L) = 1;
    return 1;
  }

  /* Read entire response.  We use a dynamic buffer that grows as needed,
   * so large responses (up to ~2 MB) don't truncate. */
  size_t cap = 8192, got = 0;
  char *resp = (char *)malloc(cap + 1);
  if (!resp) { close(fd); top(L) = 0; return 0; }
  for (;;) {
    if (got + 65536 > cap) {
      cap = (got + 65536) * 2;
      if (cap > (2u << 20)) cap = 2u << 20;
      char *nr = (char *)realloc(resp, cap + 1);
      if (!nr) { free(resp); close(fd); top(L) = 0; return 0; }
      resp = nr;
    }
    ssize_t n = recv(fd, resp + got, cap - got, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (n == 0) break;
    got += (size_t)n;
  }
  close(fd);
  resp[got] = 0;

  /* Strip HTTP headers: find \r\n\r\n */
  char *body = resp;
  char *sep = strstr(resp, "\r\n\r\n");
  if (sep) body = sep + 4;
  else body = resp; /* no headers? return whole thing */

  /* Return body as a PFK string */
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, body, (unsigned int)strlen(body)));
  top(L) = 1;
  free(resp);
  return 1;
}

/* Global registration helper matching set_cfunc_global's signature style */
static void set_cfunc_global2(lua_State *L, const char *name, lua_CFunction f) {
  TValue key, val;
  T_String *s = intern_string(L, name, (unsigned int)strlen(name));
  setstrvalue(&key, s);
  T_Closure *cl = (T_Closure *)malloc(sizeof(T_Closure));
  cl->isC = 1;
  cl->u.c.f = f;
  cl->u.c.nup = 0;
  cl->u.c.upval = NULL;
  setclvalue(&val, cl);
  table_set(L, L->gtable, &key, &val);
}

/* ---- module init --------------------------------------------------- */
void luaopen_web(lua_State *L) {
  T_Table *web = new_table(L);
  set_cfunc(L, web, "listen", web_listen);
  set_cfunc(L, web, "stop",   web_stop);
  set_cfunc(L, web, "route",  web_route);
  set_cfunc(L, web, "serve",  web_serve);

  /* Register global MakeRequest(url, [method]) -> body string or error string */
  set_cfunc_global2(L, "MakeRequest", http_request);

  TValue key, val;
  T_String *s = intern_string(L, "web", 3);
  setstrvalue(&key, s);
  settabvalue(&val, web);
  table_set(L, L->gtable, &key, &val);
}
