/* lmain.c — PFK command-line interpreter.
 *
 *  Usage:
 *    pfk                   interactive REPL
 *    pfk script.pfk ...    run PFK script file(s) in order
 *    pfk -e "code"         evaluate an inline snippet
 *    pfk -                 read a script from stdin
 *    pfk --version / -v    print version and exit
 *
 *  All standard libraries (including the PFK 2.0 additive modules
 *  coro/web/ai) are registered automatically when the state is
 *  created, so they are available in both the REPL and the
 *  file/snippet execution paths.
 *
 *  The REPL supports multi-line blocks (function definitions,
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
extern void luaopen_crypto(lua_State *L);

/* Register every standard-library module on the state.  Called from
 * main() before any execution path (REPL / file / -e / stdin). */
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
  /* PFK 2.0 additive modules: M:N goroutine pool, HTTP server, AI kernels */
  luaopen_coro2(L);
  luaopen_web(L);
  luaopen_ai(L);
  luaopen_crypto(L);
}

/* Compile + pcall a chunk.  After pcall the VM has published any
 * results into [PFK_CSTAGE .. PFK_CSTAGE+nret).  A normal script
 * wants zero public results, so we pass nresults=0 and simply drop
 * the frame; `print` and friends do their own output. */
static int dostring(lua_State *L, const char *src, size_t len, const char *name) {
  int status = compile_push(L, src, len, name);
  if (status)
    return status;               /* compile error: message is already on top */
  int nret = lua_pcall(L, 0, 0, 0);
  /* BUGFIX: a runtime error was silently swallowed (exit 0).  Surface
   * it on the stack top like a compile error so callers exit non-zero. */
  if (nret != 0)
    return 1;
  return 0;
}

/* Print the values currently on the stack (used by the REPL to echo
 * the result of a completed chunk).  Values are tab-separated for
 * multiple results, matching Lua REPL conventions. */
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

/* ---------------- interactive REPL ----------------
 * Accumulates lines until the pending chunk compiles, so multi-line
 * blocks (function ... end, if ... end, while ... end) work in the
 * prompt.  Compiles are attempted on every line; only "unfinished
 * chunk"-style errors keep the prompt in continuation mode. */
static int repl(lua_State *L) {
  char *line = NULL;
  int incomplete = 0;
  int rc = 0;

  fputs("PFK (" PFK_VERSION ") — interactive REPL. Type 'quit' to exit.\n", stdout);

  for (;;) {
    char *inp = NULL;
    size_t len;
    fputs(incomplete ? "... " : "> ", stdout);
    fflush(stdout);

    ssize_t r = getline(&inp, &len, stdin);
    if (r < 0) {
      /* EOF: flush any pending incomplete chunk, then exit. */
      if (line && *line) {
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

    /* strip trailing newline */
    while (r > 0 && (inp[r-1] == '\n' || inp[r-1] == '\r')) inp[--r] = 0;

    /* accumulate into `line` (space-separated, like Lua's REPL) */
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
      /* Only "unfinished/expected/missing/incomplete"-style errors keep
       * the REPL in continuation mode; everything else is a hard error. */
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

  L->errbuf[0] = 0;
  int status = dostring(L, src, got, filename);
  if (status != 0) {
    const char *m = lua_tostring(L, -1);
    if (!m && L->errbuf[0]) m = L->errbuf;
    fprintf(stderr, "%s: %s\n", filename, m ? m : "error");
    lua_pop(L, 1);
    free(src);
    return 1;
  }
  free(src);
  return 0;
}

/* -c in.pfk [-o out.pfkc]: compile only, write bytecode. */
extern T_Closure *pfk_compile_closure(lua_State *L, const char *src, size_t len, const char *name);
extern int pfk_dump_file(const Proto *p, const char *path);

static int compile_file(lua_State *L, const char *in, const char *out) {
  FILE *f = fopen(in, "rb");
  if (!f) { fprintf(stderr, "pfk: cannot open file '%s'\n", in); return 1; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 0) { fclose(f); return 1; }
  char *src = (char*)malloc((size_t)sz + 1);
  if (!src) { fclose(f); return 1; }
  size_t got = fread(src, 1, (size_t)sz, f);
  src[got] = 0;
  fclose(f);
  L->errbuf[0] = 0;
  T_Closure *cl = pfk_compile_closure(L, src, got, in);
  free(src);
  if (!cl) {
    fprintf(stderr, "%s: %s\n", in, L->errbuf[0] ? L->errbuf : "compile error");
    return 1;
  }
  char defout[1024];
  if (!out) {
    snprintf(defout, sizeof defout, "%s", in);
    size_t n = strlen(defout);
    if (n > 4 && strcmp(defout + n - 4, ".pfk") == 0) defout[n - 4] = 0;
    strncat(defout, ".pfkc", sizeof defout - strlen(defout) - 1);
    out = defout;
  }
  if (pfk_dump_file(cl->u.l.p, out) != 0) {
    fprintf(stderr, "pfk: cannot write '%s'\n", out);
    return 1;
  }
  return 0;
}

/* -e "code": compile + run the snippet; any output comes from the
 * snippet's own print calls.  (A future revision can publish the
 * snippet's final expressions like the REPL does.) */
static int run_snippet(lua_State *L, const char *code) {
  int status = dostring(L, code, strlen(code), "=stdin");
  if (status != 0) {
    fprintf(stderr, "pfk: %s\n", lua_tostring(L, -1));
    lua_pop(L, 1);
    return 1;
  }
  return 0;
}

/* ---------------- main ----------------
 *
 * Argument grammar:
 *   pfk                       -> REPL
 *   pfk file.pfk [more ...]   -> run each file in order
 *   pfk -e "code"             -> run snippet
 *   pfk -                     -> read whole script from stdin
 *   pfk --version / -v        -> print version, exit
 *
 * Files and -e can be mixed; the REPL only starts when NO execution
 * path was requested. */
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
      /* Read the whole script from stdin into a buffer, then run it.
       * 1 MiB is plenty for any realistic script; larger files should
       * be passed as file arguments instead. */
      char *buf = (char*)malloc(1u << 20);
      if (!buf) { lua_close(L); return 1; }
      size_t got = fread(buf, 1, 1u << 20, stdin);
      buf[got] = 0;
      /* Re-route the buffer through run_script's compile+pcall path
       * using a pseudo-filename so error messages are readable. */
      int st = dostring(L, buf, got, "=stdin");
      if (st) {
        fprintf(stderr, "=stdin: %s\n", lua_tostring(L, -1) ? lua_tostring(L, -1) : "error");
        lua_pop(L, 1);
        status = 1;
      }
      free(buf);
      have_files = 1;
    } else if (strcmp(argv[i], "-e") == 0) {
      i++;
      if (i >= argc) { fprintf(stderr, "pfk: -e needs an argument\n"); lua_close(L); return 1; }
      status |= run_snippet(L, argv[i]);
      have_files = 1;  /* prevent falling through to REPL */
    } else if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--compile") == 0) {
      if (i + 1 >= argc) { fprintf(stderr, "pfk: %s needs a file\n", argv[i]); lua_close(L); return 1; }
      const char *in = argv[++i];
      const char *out = NULL;
      if (i + 2 < argc && strcmp(argv[i + 1], "-o") == 0) { out = argv[i + 2]; i += 2; }
      else if (i + 1 < argc && strcmp(argv[i + 1], "-o") == 0) {
        fprintf(stderr, "pfk: -o needs a file\n"); lua_close(L); return 1;
      }
      status |= compile_file(L, in, out);
      have_files = 1;
    } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      printf("usage: pfk [options] [script.pfk|script.pfkc ...]\n"
             "  -e code            run code\n"
             "  -                  run script from stdin\n"
             "  -c file [-o out]   compile file to bytecode (default out: file.pfkc)\n"
             "  -v, --version      print version\n"
             "  -h, --help         this help\n");
      lua_close(L);
      return 0;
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

  /* lua_close() drains the goroutine pool (pfk_go_shutdown inside)
   * before freeing the shared state, so no worker can touch freed
   * memory. */
  lua_close(L);
  return status;
}
