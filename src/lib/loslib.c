/* loslib.c — os standard library.
 *
 *  Provides: time, date, clock, difftime, tmpname, remove,
 *            rename, execute, getenv, setlocale, execute.
 */
/* clock_gettime / CLOCK_MONOTONIC under -std=c11 need POSIX. */
#define _POSIX_C_SOURCE 200809L
#include "lcore.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/types.h>
#include <errno.h>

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
    t->hash = (T_Node *)calloc(8, sizeof(T_Node));
    t->nhsize = 8;
    t->metatable = NULL;
    settabvalue(&val, t);
    table_set(L, L->gtable, &key, &val);
    return t;
  }
  return val.u.tab;
}

/* time([table]) */
static int o_time(lua_State *L) {
  top(L) = 0;
  setnvalue(stack(L), (lua_Number)time(NULL));
  return 1;
}

/* date(format, [t]) */
static int o_date(lua_State *L) {
  StkId fmt = stack(L);
  top(L) = 0;
  if (fmt->tag != LUA_TSTRING) {
    setstrvalue(stack(L), intern_string(L, "", 0));
    return 1;
  }
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  char buf[256];
  strftime(buf, sizeof(buf), fmt->u.s->data, &tm);
  top(L) = 1;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)strlen(buf)));
  return 1;
}

/* clock() */
static int o_clock(lua_State *L) {
  top(L) = 0;
  setnvalue(stack(L), (lua_Number)clock() / CLOCKS_PER_SEC);
  return 1;
}

/* difftime(t1, t2) */
static int o_difftime(lua_State *L) {
  double t1 = stack(L)->u.n;
  double t2 = (stack(L)+1)->u.n;
  top(L) = 0;
  setnvalue(stack(L), t1 - t2);
  return 1;
}

/* tmpname() */
static int o_tmpname(lua_State *L) {
  char buf[256];
  snprintf(buf, sizeof(buf), "/tmp/lua_%d", (int)getpid());
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)strlen(buf)));
  return 1;
}

/* remove(filename [, options]) */
static int o_remove(lua_State *L) {
  StkId f = stack(L);
  top(L) = 0;
  if (f->tag == LUA_TSTRING) {
    int r = remove(f->u.s->data);
    setbvalue(stack(L), r == 0);
    setstrvalue(stack(L)+1, intern_string(L, r == 0 ? "" : "error", 5));
    top(L) = 2;
    return 2;
  }
  setbvalue(stack(L), 0);
  setstrvalue(stack(L)+1, intern_string(L, "not a string", 12));
  top(L) = 2;
  return 2;
}

/* rename(old, new) */
static int o_rename(lua_State *L) {
  StkId oldp = stack(L);
  StkId newp = stack(L)+1;
  top(L) = 0;
  if (oldp->tag == LUA_TSTRING && newp->tag == LUA_TSTRING) {
    int r = rename(oldp->u.s->data, newp->u.s->data);
    setbvalue(stack(L), r == 0);
    if (r != 0) {
      setstrvalue(stack(L)+1, intern_string(L, "error", 5));
      top(L) = 2;
      return 2;
    }
  }
  return 1;
}

/* os.execute(cmd [, timeout_seconds])
 *
 * Spawns `cmd` in a detached subprocess and returns its exit status,
 * or -1 on launch failure / timeout.  The 2nd argument, when present,
 * is a timeout in SECONDS (e.g. os.execute("sleep 999", 2)).  The
 * default when no timeout is given is 5 seconds, which keeps the
 * interpreter from ever being held up long enough to look "stuck".
 *
 * The parent only ever blocks in short bounded, non-TTY waits, so it
 * can never wedge the terminal:
 *
 *  - The child is detached from the TTY (setsid), has stdin/stdout/
 *    stderr redirected to /dev/null, and every other fd closed, so a
 *    stuck / input-reading / TTY-writing command cannot hold the
 *    interactive terminal open.
 *  - SIGTSTP/SIGTTOU/SIGTTIN are ignored in the child so a stopped
 *    background job can't stop the TTY.
 *  - The parent enforces a wall-clock deadline and reaps the child in
 *    bounded <=5ms WNOHANG+nanosleep polls, so the VM is never frozen.
 *    A command that outlives the deadline is SIGKILLed and -1 returned.
 *
 * The 2nd arg is only read when top(L) >= 2; reading an uninitialised
 * slot for a 1-arg call is what previously caused spurious long waits.
 */
static int o_execute(lua_State *L) {
  StkId c = stack(L);
  int timeout_ms = 5000; /* default 5s — short so the interpreter is
                            * never held up long enough to look "stuck". */

  /* Read the optional 2nd argument (timeout in SECONDS).
   *
   * VM C-call convention (see lvm.c do_call): arg1 lives at stack[0],
   * arg2 at stack[1], and the VM sets top(L) = nargs BEFORE invoking
   * the C fn.  So the 2nd arg exists only when nargs >= 2, i.e. when
   * top(L) >= 2.  If the caller passed just os.execute(cmd), top(L)
   * is 1 and we must NOT read stack[1] — it is uninitialised for this
   * call and treating it as a number is exactly what caused spurious
   * 30s waits that looked like a frozen terminal.
   */
  if (top(L) >= 2 && (stack(L)+1)->tag == LUA_TNUMBER) {
    double t = (stack(L)+1)->u.n * 1000.0;
    if (t >= 0.0) timeout_ms = (int)t;
  }
  if (timeout_ms < 0) timeout_ms = 0;

  if (c->tag != LUA_TSTRING) {
    setnvalue(stack(L), -1);
    top(L) = 1;
    return 1;
  }

  const char *cmd = c->u.s->data;
  pid_t pid = fork();
  if (pid < 0) {
    setnvalue(stack(L), -1);
    top(L) = 1;
    return 1;
  }
  if (pid == 0) {
    /* child: detach from TTY, close stdin, redirect output, exec. */
    setsid();

    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      int maxfd = sysconf(_SC_OPEN_MAX);
      if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
      for (int fd = 3; fd < maxfd; fd++) {
        if (fd == devnull) continue;
        close(fd);
      }
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > 2) close(devnull);
    } else {
      close(STDIN_FILENO);
      close(STDOUT_FILENO);
      close(STDERR_FILENO);
    }

    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);

    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
  }

  /* parent: bounded, non-TTY reaping with a wall-clock deadline. */
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  long start_ms = now.tv_sec * 1000L + now.tv_nsec / 1000000L;
  long deadline_ms = start_ms + timeout_ms;

  int status = 0;
  int rc = -1; /* -1 = timeout / launch failure */

  for (;;) {
    int r = waitpid(pid, &status, WNOHANG);
    if (r == pid) {
      rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      break;
    }
    if (r < 0 && errno != ECHILD) {
      rc = -1;
      break;
    }
    /* Check the deadline BEFORE sleeping so we never overshoot. */
    clock_gettime(CLOCK_MONOTONIC, &now);
    long el = now.tv_sec * 1000L + now.tv_nsec / 1000000L;
    if (el >= deadline_ms) {
      kill(pid, SIGKILL);
      int rr;
      while ((rr = waitpid(pid, &status, WNOHANG)) < 0) {
        if (errno == EINTR) continue;
        break;
      }
      rc = -1;
      break;
    }
    /* Sleep for the shorter of 5ms or the remaining time, then poll
     * again.  A single short bounded nanosleep keeps the VM responsive
     * — never a long busy-wait. */
    long rem_ms = deadline_ms - el;
    if (rem_ms > 5) rem_ms = 5;
    if (rem_ms < 1) rem_ms = 1;
    struct timespec sleep_t;
    sleep_t.tv_sec = rem_ms / 1000;
    sleep_t.tv_nsec = (long)(rem_ms % 1000) * 1000000L;
    nanosleep(&sleep_t, NULL);
  }

  setnvalue(stack(L), (double)rc);
  top(L) = 1;
  return 1;
}

/* getenv(var) */
static int o_getenv(lua_State *L) {
  StkId v = stack(L);
  top(L) = 0;
  if (v->tag == LUA_TSTRING) {
    const char *env = getenv(v->u.s->data);
    if (env)
      setstrvalue(stack(L), intern_string(L, env, (unsigned int)strlen(env)));
    else
      setnilvalue(stack(L));
  } else {
    setnilvalue(stack(L));
  }
  top(L) = 1;
  return 1;
}

/* setlocale(category [, loc]) */
static int o_setlocale(lua_State *L) {
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, "C", 1));
  return 1;
}

/* now() — epoch seconds as a float (high resolution). */
static int o_now(lua_State *L) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  top(L) = 0;
  setnvalue(stack(L), (lua_Number)ts.tv_sec + (lua_Number)ts.tv_nsec / 1e9);
  top(L) = 1;
  return 1;
}

/* sleep(seconds) — blocks the main thread for `seconds` (float ok). */
static int o_sleep_ms(lua_State *L) {
  double ms = (top(L) >= 1 && stack(L)->tag == LUA_TNUMBER) ? stack(L)->u.n : 0;
  if (ms < 0) ms = 0;
  if (ms > 0) { struct timespec req; req.tv_sec=(time_t)(ms/1000.0); req.tv_nsec=(long)((ms-(double)req.tv_sec*1000.0)*1e6); nanosleep(&req,NULL); }
  top(L)=0; return 0;
}

static int o_sleep(lua_State *L) {
  double secs = (top(L) >= 1 && stack(L)->tag == LUA_TNUMBER) ? stack(L)->u.n : 0;
  if (secs < 0) secs = 0;
  if (secs > 0) {
    struct timespec req;
    req.tv_sec = (time_t)secs;
    req.tv_nsec = (long)((secs - (double)req.tv_sec) * 1e9);
    nanosleep(&req, NULL);
  }
  top(L) = 0;
  return 0;
}

/* hostname() — local hostname string, or "" on failure. */
static int o_hostname(lua_State *L) {
  char buf[256];
  int r = gethostname(buf, sizeof(buf) - 1);
  if (r != 0) buf[0] = 0;
  else buf[sizeof(buf) - 1] = 0;
  top(L) = 0;
  setstrvalue(stack(L), intern_string(L, buf, (unsigned int)strlen(buf)));
  top(L) = 1;
  return 1;
}

/* getcwd() — current working directory, or nil on failure. */
static int o_getcwd(lua_State *L) {
  char *cwd = getcwd(NULL, 0);
  if (!cwd) {
    top(L) = 0;
    setnilvalue(stack(L));
    top(L) = 1;
    return 1;
  }
  unsigned int len = (unsigned int)strlen(cwd);
  T_String *s = intern_string(L, cwd, len);
  free(cwd);
  top(L) = 0;
  setstrvalue(stack(L), s);
  top(L) = 1;
  return 1;
}

/* exit([code]) */
static int o_exit(lua_State *L) {
  StkId c = stack(L);
  int code = (c->tag == LUA_TNUMBER) ? (int)c->u.n : 0;
  exit(code);
}

void luaopen_os(lua_State *L) {
  T_Table *lib = get_subtable(L, "os");
  set_cfunc_in_table(L, lib, "time", o_time);
  set_cfunc_in_table(L, lib, "date", o_date);
  set_cfunc_in_table(L, lib, "clock", o_clock);
  set_cfunc_in_table(L, lib, "difftime", o_difftime);
  set_cfunc_in_table(L, lib, "tmpname", o_tmpname);
  set_cfunc_in_table(L, lib, "remove", o_remove);
  set_cfunc_in_table(L, lib, "rename", o_rename);
  set_cfunc_in_table(L, lib, "execute", o_execute);
  set_cfunc_in_table(L, lib, "getenv", o_getenv);
  set_cfunc_in_table(L, lib, "setlocale", o_setlocale);
  set_cfunc_in_table(L, lib, "exit", o_exit);
  set_cfunc_in_table(L, lib, "now", o_now);
  set_cfunc_in_table(L, lib, "sleep", o_sleep);
  set_cfunc_in_table(L, lib, "sleep_ms", o_sleep_ms);
  set_cfunc_in_table(L, lib, "hostname", o_hostname);
  set_cfunc_in_table(L, lib, "getcwd", o_getcwd);
}
