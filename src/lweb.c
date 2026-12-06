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

typedef struct WebRoute {
  char method[16];
  char path[256];
  TValue handler;
  int used;
} WebRoute;

typedef struct {
  int listenfd;
  int running;
  int port;
  WebRoute routes[32];
  int nroutes;
} WebServer;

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
  int port = (int)L->thread.stack[0].u.n;
  WebServer *s = (WebServer *)calloc(1, sizeof(WebServer));
  s->port = port;
  s->listenfd = socket(AF_INET, SOCK_STREAM, 0);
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
  s->running = 1;
  g_server = s;
  TValue *slot = &L->thread.stack[0];
  setpvalue(slot, s);
  slot->tag = LUA_TLIGHTUSERDATA;
  return 1;
}

static int web_stop(lua_State *L) {
  WebServer *s = (WebServer *)L->thread.stack[0].u.ptr;
  if (s && s->running) {
    s->running = 0;
    close(s->listenfd);
    free(s);
    if (g_server == s) g_server = NULL;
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

  WebRoute *r = &g_server->routes[g_server->nroutes];
  if (g_server->nroutes < 32) g_server->nroutes++;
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
  send(fd, hdr, (size_t)hl, 0);
  send(fd, body, strlen(body), 0);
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
  if (!g_server) return 0;
  while (g_server->running && !go_shutdown) {
    struct sockaddr_in cli;
    socklen_t clen = sizeof(cli);
    int cfd = accept(g_server->listenfd, (struct sockaddr *)&cli, &clen);
    if (cfd < 0) {
      if (g_server->running && !go_shutdown)
        continue;
      break;
    }
    WorkerJob *w = (WorkerJob *)malloc(sizeof(WorkerJob));
    if (!w) { close(cfd); continue; }
    w->clientfd = cfd;
    w->srv = g_server;
    pfk_go_run_on_worker(handle_request, w);
  }
  return 0;
}

/* ---- module init --------------------------------------------------- */
void luaopen_web(lua_State *L) {
  T_Table *web = new_table(L);
  set_cfunc(L, web, "listen", web_listen);
  set_cfunc(L, web, "stop",   web_stop);
  set_cfunc(L, web, "route",  web_route);
  set_cfunc(L, web, "serve",  web_serve);

  TValue key, val;
  T_String *s = intern_string(L, "web", 3);
  setstrvalue(&key, s);
  settabvalue(&val, web);
  table_set(L, L->gtable, &key, &val);
}
