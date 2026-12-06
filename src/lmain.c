/* lmain.c — PFK command-line interpreter.
 *
 *  Usage:
 *    pfk              interactive REPL
 *    pfk file.lua ... run script files
 *    pfk -e "code"   evaluate code snippets
 *    pfk --version   print version and exit
 *
 *  Standard libraries are registered automatically when the state
 *  is created.  The REPL supports multi-line blocks (function definitions,
 *  if/for/while) by accumulating input until the chunk compiles.
 */
#include "lua.h"
#include "lcore.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* public entry points defined in other translation units */
extern int  compile_push(lua_State *L, const char *src, size_t len, const char *name);
extern void luaopen_base(lua_State *L);
extern void luaopen_string(lua_State *L);
extern void luaopen_math(lua_State *L);
extern void luaopen_table(lua_State *L);
extern void luaopen_os(lua_State *L);
extern void luaopen_io(lua_State *L);
extern void luaopen_coroutine(lua_State *L);
extern void luaopen_utf8(lua_State *L);
extern void luaopen_debug(lua_State *L);
extern void luaopen_coro2(lua_State *L);
extern void luaopen_web(lua_State *L);
extern void luaopen_ai(lua_State *L);

static void load_stdlibs(lua_State *L) {
  luaopen_base(L);
  luaopen_string(L);
  luaopen_math(L);
  luaopen_table(L);
  luaopen_os(L);
  luaopen_io(L);
  luaopen_coroutine(L);
  luaopen_utf8(L);
  luaopen_debug(L);
  /* PFK 2.0 additive modules */
  luaopen_coro2(L);
  luaopen_web(L);
  luaopen_ai(L);
}

/* Execute a chunk: compile, then pcall it.  After pcall the VM has
 * published any results into [PFK_CSTAGE .. PFK_CSTAGE+nret).  For a
 * normal script we want zero public results, so we pass nresults=0 and
 * simply drop the frame. */
static int dostring(lua_State *L, const char *src, size_t len, const char *name) {
  int status = compile_push(L, src, len, name);
  if (status)
    return status;               /* compile error: message is already on top */
  int nret = lua_pcall(L, 0, 0, 0);
  (void)nret;
  return 0;
}

static void print_results(lua_State *L) {
  int n = lua_gettop(L);
  if (n == 0) return;
  for (int i = 1; i <= n; i++) {
    if (i > 1) fputc(' ', stdout);
    const char *s = lua_tostring(L, i);
    if (s) {
      fputs(s, stdout);
    } else if (lua_isboolean(L, i)) {
      fputs(lua_toboolean(L, i) ? "true" : "false", stdout);
    } else if (lua_isnil(L, i)) {
      fputs("nil", stdout);
    } else if (lua_isnumber(L, i)) {
      lua_Number d = lua_tonumber(L, i);
      if (d == (lua_Integer)d)
        printf("%d", (int)d);
      else
        printf("%.14g", d);
    } else {
      printf("<%s>", lua_typename(L, lua_type(L, i)));
    }
  }
  if (n > 1) fputc('\n', stdout);
  lua_settop(L, 0);
}

/* ---------------- interactive REPL ---------------- */
static int repl(lua_State *L) {
  char *line = NULL;
  size_t cap = 0;
  int incomplete = 0;
  int rc = 0;

  fputs("PFK (" PFK_VERSION ") — interactive REPL. Type 'quit' to exit.\n", stdout);

  for (;;) {
    fputs(incomplete ? "... " : "> ", stdout);
    fflush(stdout);

    size_t len;
    char *inp = NULL;
    ssize_t r = getline(&inp, &len, stdin);
    if (r < 0) {
      if (line && *line) { /* flush pending incomplete chunk */
        int st = dostring(L, line, strlen(line), "=stdin");
        if (st) {
          fprintf(stderr, "pfk: %s\n", lua_tostring(L, -1));
          lua_pop(L, 1);
          rc = 1;
        } else
          print_results(L);
      }
      free(inp); free(line);
      break;
    }
    if (r == 0) { free(inp); free(line); break; }

    /* strip newline */
    while (r > 0 && (inp[r-1] == '\n' || inp[r-1] == '\r')) inp[--r] = 0;

    if (r == 0 && !incomplete) { free(inp); continue; }

    /* accumulate into `line` */
    size_t oldlen = line ? strlen(line) : 0;
    line = (char*)realloc(line, oldlen + r + 2);
    if (!line) { free(inp); rc = 1; break; }
    if (!oldlen && line[0]) { memset(line, 0, 1); }
    if (oldlen) line[oldlen] = ' ';
    memcpy(line + oldlen + (oldlen ? 1 : 0), inp, r);
    line[oldlen + (oldlen ? 1 : 0) + r] = 0;
    free(inp); inp = NULL;

    int status = dostring(L, line, strlen(line), "=stdin");
    if (status == 0) {
      print_results(L);
      free(line); line = NULL;
      incomplete = 0;
    } else {
      const char *err = lua_tostring(L, -1);
      lua_pop(L, 1);
      if (err && (strstr(err, "unfinished") || strstr(err, "expected") ||
                  strstr(err, "missing") || strstr(err, "incomplete"))) {
        incomplete = 1;
      } else {
        fprintf(stderr, "pfk: %s\n", err ? err : "compile error");
        free(line); line = NULL;
        incomplete = 0;
        rc = 1;
      }
    }
  }

  free(line);
  return rc;
}

/* ---------------- run files / -e snippets ---------------- */
static int run_script(lua_State *L, const char *filename) {
  FILE *f = fopen(filename, "rb");
  if (!f) {
    fprintf(stderr, "pfk: cannot open file '%s'\n", filename);
    return 1;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *src = (char*)malloc((size_t)sz + 1);
  if (!src) { fclose(f); return 1; }
  size_t got = fread(src, 1, (size_t)sz, f);
  src[got] = 0;
  fclose(f);

  int status = dostring(L, src, got, filename);
  if (status != 0) {
    fprintf(stderr, "%s: %s\n", filename, lua_tostring(L, -1) ? lua_tostring(L, -1) : "error");
    lua_pop(L, 1);
    free(src);
    return 1;
  }
  free(src);
  return 0;
}

static int run_snippet(lua_State *L, const char *code) {
  /* -e is the REPL-like path: publish the script's results and let
   * print_results() display them.  dostring() currently returns 0
   * results to lua_pcall, so we call it with a small nresults via a
   * helper below.  For now, just run the snippet and let its own
   * `print` calls do the work; no extra result publishing. */
  int status = dostring(L, code, strlen(code), "=stdin");
  if (status != 0) {
    fprintf(stderr, "pfk: %s\n", lua_tostring(L, -1));
    lua_pop(L, 1);
    return 1;
  }
  return 0;
}

/* ---------------- main ---------------- */
int main(int argc, char **argv) {
  lua_State *L = luaL_newstate();
  if (!L) { fprintf(stderr, "pfk: not enough memory\n"); return 1; }

  /* Register all stdlib modules up-front so they are available in
   * both the REPL and file/snippet execution paths. */
  load_stdlibs(L);

  int have_files = 0;
  int status = 0;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-") == 0) {
      char *buf = (char*)malloc(1u << 20);
      if (!buf) { lua_close(L); return 1; }
      size_t got = fread(buf, 1, 1u << 20, stdin);
      buf[got] = 0;
      status |= run_script(L, "=stdin");
      free(buf);
      have_files = 1;
    } else if (strcmp(argv[i], "-e") == 0) {
      i++;
      if (i >= argc) { fprintf(stderr, "pfk: -e needs an argument\n"); lua_close(L); return 1; }
      status |= run_snippet(L, argv[i]);
      have_files = 1;  /* prevent falling through to REPL */
    } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
      printf("%s\n", PFK_VERSION);
      lua_close(L);
      return 0;
    } else {
      status |= run_script(L, argv[i]);
      have_files = 1;
    }
  }

  if (!have_files)
    status = repl(L);

  lua_close(L);
  return status;
}
