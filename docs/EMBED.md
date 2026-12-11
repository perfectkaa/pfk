# Embedding PFK in C

PFK exposes two layers of C API:

1. **The stable `lua_*` API** — a subset of Lua 5.4's public API.
2. **The `pfk_*` convenience layer** — thin wrappers for common patterns.

Public header: `include/lua.h`.

```sh
cc -Iinclude myapp.c -o myapp <link PFK objects> -lm
```

## Contents

- [Minimal example](#minimal-example)
- [Creating a state](#creating-a-state)
- [Running code](#running-code)
- [Registering a C function](#registering-a-c-function)
- [Calling a PFK function from C](#calling-a-pfk-function-from-c)
- [Inspecting values](#inspecting-values)
- [Channels / goroutines](#channels--goroutines)
- [Web server module](#web-server-module)
- [Performance tips](#performance-tips)

## Minimal example

```c
#include "lua.h"
#include <stdio.h>

int main(void) {
  lua_State *L = pfkL_newstate();   /* state + all standard libraries */
  if (!L) return 1;

  int r = pfk_call_string(L, "print(1 + 2)", 1);
  if (r != 0)
    fprintf(stderr, "pfk error: %s\n", lua_tostring(L, -1));

  pfk_close(L);
  return 0;
}
```

## Creating a state

```c
lua_State *L  = pfkL_newstate();        /* default allocator, all libs */
lua_State *L2 = pfk_newstate(my_alloc, my_ud);  /* custom allocator */
lua_State *L3 = pfk_newstate(NULL, NULL);        /* bare, no libs */
```

## Running code

```c
int r  = pfk_call_string(L, "local x = 10; print(x)", LUA_MULTRET);
int r2 = pfk_dofile(L, "script.pfk");
```

## Registering a C function

```c
static int add(lua_State *L) {
  double a = lua_tonumber(L, 1);
  double b = lua_tonumber(L, 2);
  lua_pushnumber(L, a + b);
  return 1;                       /* number of results */
}

int main(void) {
  lua_State *L = pfkL_newstate();
  pfk_register_cfunction(L, "add", add);
  pfk_call_string(L, "print(add(2, 3))", 1);
  pfk_close(L);
  return 0;
}
```

## Calling a PFK function from C

```c
lua_getglobal(L, "myFunc");
lua_pushnumber(L, 42);
int r = lua_pcall(L, 1, 1, 0);
if (r == 0)
  printf("result: %g\n", lua_tonumber(L, -1));
lua_pop(L, 1);
```

## Inspecting values

```c
int t = lua_type(L, -1);
if      (t == LUA_TNUMBER)  double d = lua_tonumber(L, -1);
else if (t == LUA_TSTRING)  const char *s = lua_tostring(L, -1);
else if (t == LUA_TTABLE)   /* lua_next / lua_gettable */
else if (t == LUA_TBOOLEAN) int b = lua_toboolean(L, -1);
```

## Channels / goroutines

Concurrent units are driven from PFK scripts via the `coro` module
(`coro.chan.new()`, `.send()`, `.recv()`, `.close()`), not from a C
ring-queue API. The stable contract is the PFK-level `coro.chan`
surface; the C-side worker pool is internal to `lvm.c` and is tuned
at runtime with `PFK_GO_POOL_SIZE` / `PFK_GO_IDLE_SLEEP` rather than a
public C handle.

From C you can spawn a goroutine by calling the global `go` through
`pfk_call_string`, or register your own C worker and call
`pfk_go_run_on_worker()` (declared in `include/lcore.h`, an internal
header) to run a callback on the shared pool without spawning a new OS
thread.

## Web server module

The `web` module registers three functions on every state:

- `web.listen(port)` — bind a loopback TCP port, return a server handle
- `web.stop(srv)`    — close the listener
- `web.serve(srv, handler)` — enter the accept loop; `handler` is an
  inline C callback (no per-request pthreads)

From C, drive it with `pfk_call_string`:

```c
pfk_call_string(L,
  "local s = web.listen(18080)\n"
  "web.serve(s, function(req)\n"
  "  print(req.body)\n"
  "end)\n", 0);
```

On phones, keep the accept loop single-threaded; the pool defaults to
one worker with a 10 ms idle sleep to limit heat.

## Performance tips

- Build with `-O2` (default); use `make fast` for desktop `-Ofast -flto`.
- Prefer `lua_rawget` / `lua_rawset` when no metamethods are involved.
- Cache C-function values on the stack instead of re-pushing each call.
- Use `lua_pushlstring` with known lengths to avoid hidden `strlen`.
- Cap goroutine pool size with `PFK_GO_POOL_SIZE` (default 1, capped
  at `min(8, nproc)`; the pool is lazy so 0 threads if no `go`) and
  tune `PFK_GO_IDLE_SLEEP` (default 10 ms, set 0 to disable) for heat.
