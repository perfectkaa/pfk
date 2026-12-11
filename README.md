# PFK — Fast, Embeddable Scripting Language

**PFK** is a small, fast, embeddable scripting language written in
clean C11, with Lua-5.4-flavoured semantics. It compiles source to
bytecode and runs it on a compact stack/register VM. The project ships
with a CLI, standard libraries, coroutines, Go-style
goroutine/channel sugar, a web-server module, and AI/numeric
primitives — designed to run from a desktop down to a phone (Termux)
without thermal throttling.

## Vision (long-term)

PFK aims to be **one small binary that is many tools**:

- A **scripting language** you can embed in any C program through a
  stable, familiar `lua_*` API plus a thin `pfk_*` convenience layer.
- A **universal-syntax host**: the same binary accepts Lua syntax and
  optional "universal" aliases (`let`, `fn`, `match`, Python-style
  `if:`/`while:` colons) so developers from other languages can
  pick up scripts quickly.
- A **concurrency runtime**: Go-style `goroutine`/`chan` sugar on top
  of a phone-heat-safe M:N worker pool (lazy, single worker by
  default, idle sleep, capped at 8 threads).
- A **web + AI host**: an inline-callback HTTP server module and a
  tensor/tiny-ML kernel module built on the same VM, so a single
  binary can serve HTTP and run numeric/ML workloads.

Everything is opt-in and layered: the stable core stays small and
portable; the extras (web, ai, concurrency) only add heat/memory when
you use them.

## Goals

- **Small & fast** — single binary, C11, `-O2`, bytecode VM
- **Easy to embed** — one public header (`include/lua.h`), stable
  `lua_*` API plus `pfk_*` helpers
- **Portable & phone-friendly** — parallel build target that works on
  Termux; `make phone` for the smallest single-worker build
- **Thread-safe-by-default** — goroutines share a capped, idle-aware
  worker pool; no per-request/per-goroutine threads

## Status

PFK 2.0 is an experimental but self-contained compiler.

**Stable core (reliable today):**
- expression evaluation: arithmetic, comparison, logical, string
  concatenation, `print`, global/local assignment
- `if` / `while` / `for` / `repeat` control flow
- functions, tables, and the standard library
- coroutines, and the Go-style `goroutine`/`chan` sugar
- universal-syntax aliases: `let`, `fn`, `match`, Python-style
  `if:` / `while:` colons, `fn(x) => expr` lambdas, `:=` short
  local assign, `elif` alias
- a web-server module (`web.listen` / `web.stop` / `web.serve`) that
  binds a loopback port and serves HTTP without extra threads
- AI/dev-tool and fast-numeric primitives (`ai.tensor`, `ai.matmul`,
  `ai.softmax`, ...) on the same VM

Functions are real now: every `function`/`fn` has its own prototype,
parameters are bound, recursion (incl. mutual) works, `local a, b = f()`
unpacks multiple returns, and nested functions capture locals as true
upvalues (`tests/test_closures.pfk`). Goroutine access to the shared
global table is safe (global shared-state lock); see `docs/USAGE.md` →
*Known limitations*.

Also working (each covered by a test file):

- generic `for k, v in pairs(t)` / `ipairs(t)` / custom iterators, `next`
- real error handling: `pcall`, `xpcall`, `error`, `assert`; runtime
  errors ("attempt to index a nil value", "attempt to call a nil value",
  stack overflow) can be caught, and uncaught ones exit with status 1
- methods: `function obj:m()`, `obj:m()`, `function a.b.c()`, string
  methods `s:upper()`, `("x"):rep(3)`
- modules: `require` (with `package.path` / `PFK_PATH`, `package.loaded`
  caching, loop detection), `dofile`, `load`
- `//` floor division, string comparison `"a" < "b"`, Lua-correct
  `string.format` / `sub` / `byte` / `rep`, `table.insert` / `remove` / `concat`

## Roadmap

| Phase | Focus | Status |
|-------|-------|--------|
| 1 | Stable core: exprs, control flow, stdlib | ✅ done |
| 2 | Phone-friendly build + concurrency (M:N pool, chan) | ✅ done |
| 3 | Universal syntax aliases + web/ai modules | ✅ done |
| 4 | Real closure/upvalue table (local closures, nested fns) | ✅ done |
| 5 | Goroutine thread-safety: safe shared-global access | ✅ done (shared-state lock) |
| 6 | Bytecode persistence (`pfk -c`, `.pfkc`) ✅ / JIT experiments 🔬 | partial |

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

Requirements: a C11 compiler (`cc` / `gcc` / `clang`) and `libm`
(+ `libpthread` for the concurrency/web modules).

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
each script's output to stdout, so a one-shot (output-only) sandbox
session can verify everything.

## Script Syntax (simplified)

PFK keeps a Lua-like syntax plus optional "universal" aliases. Full
reference and feature-status matrix: `docs/SYNTAX.md`.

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
fn add(a, b)              -- Rust-style function (global name; see limitation)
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
plus the PFK 2.0 additive modules `coro` (channels + `go`), `web`
(HTTP), and `ai` (tensors/ML).  Extended stdlib: `string.reverse`,
`string.trim`, `string.startswith`, `string.endswith`, `table.pack`,
`table.has`, `table.clear`, `math.deg`, `math.rad`, `math.clamp`,
`math.tau`, `utf8.char`, plus top-level aliases `abs`/`deg`/`rad`/
`clamp`.  Table-field calls through them are accepted and threaded
through the VM but not yet covered by asserted unit tests — treat as
experimental.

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

## Documentation

| File | Audience |
|------|----------|
| `docs/SYNTAX.md` | PFK script reference + feature-status matrix |
| `docs/USAGE.md` | CLI, build, tests, known limitations, heat knobs, trace flags |
| `docs/EMBED.md` | C embedding guide (lua_* + pfk_* API) |
| `docs/ARCHITECTURE.md` | internal design: modules, bytecode, register model, M:N pool |

## File layout

```
Makefile
README.md
docs/
  SYNTAX.md      # PFK script reference + status matrix
  USAGE.md       # CLI, build, tests, limitations, heat/trace knobs
  EMBED.md       # C embedding guide
  ARCHITECTURE.md# internal design notes
include/
  lua.h          # public C API (PFK + legacy lua_ names)
  lcore.h        # internal value/table/bytecode definitions
  llex.h         # lexer token kinds + operator codes
  lprefix.h      # build-time version / compat macros
src/
  lstate.c       # state, allocator, string interning
  ltable.c       # table get/set/len
  llex.c         # lexer
  lcompile.c     # parser + bytecode generator
  lvm.c          # bytecode VM + shared M:N goroutine pool
  lapi.c         # public C API + PFK helpers
  lbaselib.c     # base library (print, pairs, pcall, ...)
  lstrlib.c      # string library
  lmathlib.c     # math library
  ltablib.c      # table library
  loslib.c       # os library
  lbiolib.c      # io library
  lcorolib.c     # coroutines
  lcoro2.c       # go / coro / chan (M:N pool + ring channels)
  lutf8lib.c     # utf8
  ldebuglib.c    # debug
  lai.c          # AI / tensor / ML primitives
  lweb.c         # web-server module
  lmain.c        # CLI entry point
tests/
  test.pfk             # stable-core demonstration
  test_powmod.pfk      # power + modulo
  test_if.pfk          # if / elseif / else
  test_math.pfk        # math stdlib
  test_string.pfk      # string stdlib
  test_logical.pfk     # and / or / not
  test_locals.pfk      # local reassignment
  test_calls.pfk       # function definitions + calls
  test_go.pfk          # goroutine + channel smoke test
  test_universal.pfk   # universal-syntax alias test
  test_ai.pfk          # AI primitive smoke test
  test_web.pfk         # web-server module test
  test_fast.pfk        # fast-numeric tight-loop smoke test
```

## Speed notes

- Bytecode VM with stack dispatch; no per-call allocation on hot paths
- String interning via FNV-1a hash (length stored alongside the buffer)
- Default `-O2` build; `make fast` unlocks `-Ofast -flto -march=native`
- Channel worker pool is lazy and defaults to a single OS thread on
  phones; `PFK_GO_POOL_SIZE` (cap `min(8, nproc)`) and
  `PFK_GO_IDLE_SLEEP` (default 10 ms) tune concurrency without extra heat
- Web module uses inline callbacks (no per-request pthreads)
- Table arrays grow by doubling; `strlen` is avoided on hot string
  paths by storing string length alongside the buffer

## License

Public domain.
