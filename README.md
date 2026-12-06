# PFK — Fast, Embeddable Scripting Language

**PFK** is a small, fast, embeddable scripting language written in clean C11.
It compiles source to bytecode and runs it on a compact stack VM.
The project ships with a CLI, standard libraries, coroutines,
goroutine/channel sugar, and a web server module for the AI-dev-tool
and fast-numeric use cases.

## Goals

- **Small & fast** — single binary, C11, `-O2`, bytecode stack VM
- **Easy to embed** — single public header (`include/lua.h`), stable `lua_*` API
  plus a thin `pfk_*` convenience layer
- **Portable & phone-friendly** — parallel build target that works on
  Termux without thermal throttling; `make phone` for the smallest
  single-worker build
- **One binary, many modes** — run as a CLI, a web server, or an
  AI/dev-tool host: the same binary supports Lua syntax, optional
  "universal" aliases (`let`, `fn`, `match`, `goroutine`, `chan`),
  and the Go-style channel API

## Status

PFK 2.0 is an experimental but self-contained compiler.
The **stable core** covers:

- expression evaluation: arithmetic, comparison, logical, string
  concatenation, `print`, global/local assignment
- `if` / `while` / `for` control flow
- functions, tables, and the standard library
- coroutines, and the Go-style `goroutine`/`chan` sugar
- universal-syntax aliases: `let`, `fn`, `match`, Python-style
  `if:` / `while:` colons
- a web-server module (`web.listen` / `web.stop`) that binds a
  loopback port and can serve HTTP requests without extra threads
- AI/dev-tool and fast-numeric primitives built on the same VM

Larger constructs (recursive functions, multi-value `local`
declarations, and goroutine access to the shared global table) are
still being hardened. See `docs/USAGE.md` → *Known limitations*
for the current list.

## Building

```sh
make               # parallel -O2 build of ./pfk
make test          # runs every test in tests/test_*.pfk
make quick         # incremental rebuild (re-links only changed files)
make phone         # smallest build: single worker + -Os
make fast          # -Ofast -flto -march=native (desktop, optional)
make slim          # excludes web + ai modules for a lean binary
make clean
```

Requirements: a C11 compiler (`cc` / `gcc` / `clang`) and `libm`.

> The build defaults to `-j$(nproc)`, so a full build finishes in a
> few seconds even on a phone. Never run the serial link by hand —
> that was the original "stuck build" failure mode on Termux.

## Using the CLI

```sh
./pfk tests/test.pfk          # run a script file
./pfk -e 'print(1+2)'         # evaluate a snippet
./pfk -                       # read a script from stdin
./pfk --version               # print version
./pfk                        # interactive REPL (optional)
```

The test suite is intentionally **file-based**: `make test` streams
each script's output to stdout, so a one-shot (output-only, no terminal
input) sandbox session can verify everything.

## Script Syntax (simplified)

PFK keeps a Lua-like syntax plus optional "universal" aliases.
Full reference and feature-status matrix: `docs/SYNTAX.md`.

### Stable core (reliable today)

```pfk
-- numbers, strings, booleans
1, 3.14, "hello", 'hi', true, false, nil

-- arithmetic & comparison (chained)
1 + 2 + 3, 4 * 5, 2 ^ 3, 10 % 3
3 > 2, 3 >= 4, 3 == 3, 3 ~= 2

-- string concatenation
"concat" .. " works"

-- print + global assignment
print("hello")
answer = 42
print(answer)
```

### Universal aliases (optional, on top of the Lua core)

```pfk
let x = 1                 -- Rust/JS-style local
fn add(a, b)              -- Rust-style function
  return a + b
end
match 2 {                 -- Rust-style dispatch
  1 => print("one"),
  2 => print("two")
}
goroutine(function()      -- Go-style concurrent unit
  ...
end)
```

### Standard libraries

`string`, `table`, `math`, `os`, `io`, `coroutine`, `utf8`, `debug`,
`coro` (channels), `web` (HTTP), and the `ai` primitives are registered
on every state. Treat table-field calls through them as **experimental**:
they are accepted and threaded through the VM but not yet covered by
asserted unit tests.

## Embedding in C

See `docs/EMBED.md`. Quick example:

```c
#include "lua.h"

int main(void) {
  lua_State *L = pfkL_newstate();          /* state + all std libs */
  pfk_call_string(L, "print(1 + 2)", 1);   /* compile + pcall snippet */
  pfk_close(L);
  return 0;
}
```

Register a C function:

```c
static int my_add(lua_State *L) {
  double a = lua_tonumber(L, 1);
  double b = lua_tonumber(L, 2);
  lua_pushnumber(L, a + b);
  return 1;
}
pfk_register_cfunction(L, "add", my_add);  /* binds a C fn into the state */
```

## File layout

```
Makefile
README.md
docs/
  SYNTAX.md    # PFK simplified-syntax reference
  EMBED.md     # C embedding guide
  USAGE.md     # CLI usage, build guide, known limitations
include/
  lua.h        # public C API (PFK + legacy lua_ names)
  lcore.h      # internal value/VTable definitions
  llex.h       # lexer definitions
  lprefix.h    # config macros
src/
  lstate.c     # state, tables, string interning
  llex.c       # lexer
  lcompile.c   # parser + bytecode generator
  lvm.c        # bytecode VM
  lapi.c       # public C API + PFK helpers
  lbaselib.c   # base library (print, pairs, pcall, ...)
  lstrlib.c    # string library
  lmathlib.c   # math library
  ltablib.c    # table library
  loslib.c     # os library
  lbiolib.c    # io library
  lcorolib.c   # coroutines
  lcoro2.c     # channel ring-queue + worker pool
  lutf8lib.c   # utf8
  ldebuglib.c  # debug
  lai.c        # AI / dev-tool primitives
  lweb.c       # web-server module
  lmain.c      # CLI entry point
tests/
  test.pfk         # stable-core demonstration
  test_go.pfk      # goroutine + channel smoke test
  test_ai.pfk      # AI / dev-tool primitive smoke test
  test_fast.pfk    # fast-numeric smoke test
  test_universal.pfk  # universal-syntax alias test
  test_web.pfk     # web-server module test
  ... (other core-language tests)
```

## Speed notes

- Bytecode VM with stack dispatch; no per-call allocation on hot paths
- String interning via FNV-1a hash
- Default `-O2` build; `make fast` unlocks `-Ofast -flto -march=native`
- Channel worker pool defaults to a single OS thread on phones;
  `PFK_GO_POOL_SIZE` (cap 8) and `PFK_GO_IDLE_SLEEP` (default 10 ms)
  tune concurrency without extra heat
- Web module uses inline callbacks (no per-request pthreads)
- Table arrays grow by doubling; `strlen` is avoided on hot string
  paths by storing string length alongside the buffer

## License

Public domain.
