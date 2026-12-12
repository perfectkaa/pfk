# PFK — Fast, Embeddable Scripting Language

**PFK** is a small, fast scripting language with Lua-5.4-flavoured semantics,
written in clean C11. Source compiles to bytecode that runs on a compact
stack/register VM. It runs from a desktop down to a phone (Termux) without
thermal throttling — a program that never spawns a goroutine creates **zero**
OS threads.

If you only remember one thing:

```pfk
fn fib(n) if n < 2 then return n end; return fib(n-1) + fib(n-2) end
print(fib(25))            -- 75025
```

---

## Start here

| I want to… | Read |
|------------|------|
| **Write PFK today** | → [5-minute quick start](#5-minute-quick-start) |
| Look up **syntax / operators / aliases** | [`docs/SYNTAX.md`](docs/SYNTAX.md) |
| **Build, run, test** — CLI, make targets, env knobs | [`docs/USAGE.md`](docs/USAGE.md) |
| **Embed PFK in my C program** | [`docs/EMBED.md`](docs/EMBED.md) |
| Understand **how it works** (contributors) | [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) |

## 5-minute quick start

```sh
# 1. Build (parallel, a few seconds — even on a phone)
make

# 2. Run a file
./pfk myscript.pfk

# 3. Or evaluate inline
./pfk -e 'print(2 ^ 10)'

# 4. Run the test suite
make test
```

A first PFK script:

```pfk
-- hello.pfk
local name = "PFK"
print("hello, " .. name)          -- string concatenation

local squares = {}
for i = 1, 5 do
  table.insert(squares, i * i)      -- append; arrays are 1-based
end
print(table.concat(squares, ", "))   -- "1, 4, 9, 16, 25"

local add = fn(a, b) => a + b   -- one-line lambda
print(add(2, 3))
```

```sh
$ ./pfk hello.pfk
hello, PFK
1, 4, 9, 16, 25
5
```

Every language you know has an alias in PFK — mix them freely:

```pfk
let x = 40                  -- Rust / JS style local
if x > 30:                  -- Python-style colon block
  print("big")
elif x > 10:                -- C / Python elif
  print("medium")
end
match 2 {                   -- Rust-style dispatch
  1 => print("one"),
  2 => print("two"),
  _ => print("else")
}
```

## What PFK is

- **Small & fast** — one C11 binary, `-O2`, bytecode VM; no runtime deps
- **Easy to embed** — one public header (`include/lua.h`), stable `lua_*` API
  plus a thin `pfk_*` convenience layer
- **Portable & phone-friendly** — parallel build target that works on Termux;
  `make phone` for the smallest single-worker build
- **Concurrency when you want it** — Go-style `goroutine` / `chan` sugar on an
  M:N pool that is *lazy* (0 threads if you never call `go`) and idle-aware

The optional extras — web server, AI/numeric primitives, goroutines — are
layered on top and only add heat or memory **when you use them**. The stable
core stays small.

## Status

PFK 1.0 is an experimental but self-contained compiler. The core is stable;
the extras are opt-in.

**Stable core (covered by `make test`):**
- Expressions: arithmetic, comparison, logical, `..` concat, `#` string length
- Control flow: `if` / `while` / numeric `for` / generic `for` / `repeat`
- Real functions: own prototype, parameters, recursion, multi-return, true
  closures/upvalues, methods (`obj:m()`, string methods)
- Tables: array + hash parts, `pairs` / `ipairs`, `next` (build arrays
  with `table.insert`; `t[i] = v` into an empty table is a known
  limitation — see [`docs/USAGE.md`](docs/USAGE.md))
- Errors: catchable `pcall` / `xpcall` / `error` / `assert`; uncaught errors
  exit with status 1
- Modules: `require` with caching + loop detection, `dofile`, `load`
- Bytecode: compile to `.pfkc` with `pfk -c`, run it back, corrupt files
  rejected cleanly
- Standard libraries: `string`, `table`, `math`, `os`, `io`, `utf8`,
  `coroutine`, `coro`, `debug`, `package`
- Concurrency: `coro` channels + `goroutine` sugar on a shared M:N pool
- Optional modules: `web` (loopback HTTP, inline callbacks, no per-request
  threads) and `ai` (tensor / tiny-ML primitives)

**Known limits** (full list in [`docs/USAGE.md`](docs/USAGE.md)): no `...`
varargs, no metatable `__index` enforcement yet, recursion depth-guarded at
2500 frames, `string.find` is plain substring (no Lua patterns).

## Roadmap

| Phase | Focus | Status |
|-------|-------|--------|
| 1 | Stable core: exprs, control flow, stdlib | ✅ done |
| 2 | Phone build + concurrency (M:N pool, chan) | ✅ done |
| 3 | Universal syntax aliases + web/ai modules | ✅ done |
| 4 | Real closures / upvalue table | ✅ done |
| 5 | Goroutine thread-safety (shared-state lock) | ✅ done |
| 6 | Bytecode persistence (`pfk -c`, `.pfkc`) | ✅ done |
| 7 | JIT experiments, varargs, metatables | 🔬 in progress |

## Building

```sh
make            # parallel -O2 build of ./pfk
make test       # fast suite (no subprocesses — safe on Termux)
make test-slow  # adds go / web / ai / fast / os.execute tests (bounded)
make quick      # incremental rebuild (re-links only changed files)
make phone      # smallest build: -Os, single worker (Termux-friendly)
make fast       # -Ofast -flto -march=native (desktop)
make slim       # excludes web + ai modules for a lean binary
make clean
```

Requirements: a C11 compiler (`cc` / `gcc` / `clang`) + `libm`
(+ `libpthread` for the concurrency/web modules).

The build always runs with `-j$(nproc)` — a full build finishes in seconds
even on a phone. The original "stuck build" on Termux was a serial link of
~20 objects; never run it by hand.

## CLI

```
Usage: pfk [options] [script.pfk | script.pfkc ...]

  -e code              run an inline snippet
  -                    read a script from stdin
  -c file [-o out]     compile file to bytecode (default out: file.pfkc)
  -v, --version        print version
  -h, --help           this help
```

```sh
./pfk tests/test.pfk                # run a script
./pfk -e 'print(1 + 2)'             # snippet
echo 'print(1+2)' | ./pfk -         # stdin
./pfk -c script.pfk                 # -> script.pfkc, then ./pfk script.pfkc
./pfk                               # interactive REPL
```

## Standard library

The full reference with examples is [`docs/SYNTAX.md` → Standard library](docs/SYNTAX.md).

| Module | Highlights |
|--------|-----------|
| `string` | `len sub byte rep format find gsub upper lower` + new: `reverse trim startswith endswith` |
| `table` | `insert remove concat unpack sort` + new: `pack has clear` |
| `math` | `abs floor ceil sqrt exp log sin cos tan …` + new: `deg rad clamp` and constant `tau` |
| `os` | `time clock date execute rename remove tmpname getenv` |
| `io` | `open(path, mode)` honours `r/w/a` (+`+b`); `read(f, fmt)`, `write(f, ...)` |
| `utf8` | `len codepoint` + new: `char` |
| `coroutine` | `create resume yield status wrap` |
| `coro` | PFK concurrency: `go fn`, `sleep`, `chan.new/send/recv/close` |
| `web` | `listen stop serve` + `route` — loopback HTTP, inline callbacks |
| `ai` | `tensor matmul softmax sigmoid relu cross_entropy` |
| top-level | `abs` `deg` `rad` `clamp` aliases, `print` `type` `tostring` `tonumber` `pcall` `xpcall` `assert` `error` `require` `dofile` `load` `pairs` `ipairs` `next` `select` |

## Embedding in C

See [`docs/EMBED.md`](docs/EMBED.md). The whole story in four lines:

```c
#include "lua.h"

int main(void) {
  lua_State *L = pfkL_newstate();            /* state + all std libs */
  pfk_call_string(L, "print(1 + 2)", 1);     /* compile + pcall snippet */
  pfk_close(L);
  return 0;
}
```

Register your own C function with `pfk_register_cfunction(L, "add", my_add);`
— it becomes callable from scripts as a normal global.

## Where to go next

- **Reference** → [`docs/SYNTAX.md`](docs/SYNTAX.md) · **Building & testing** →
  [`docs/USAGE.md`](docs/USAGE.md) · **C embedding** → [`docs/EMBED.md`](docs/EMBED.md)
- **Contributors** → [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)
- **Performance work in progress** → [`OPTIMIZE.md`](OPTIMIZE.md)

## Examples Directory

The `examples/` folder contains runnable PFK scripts demonstrating builtins and patterns:

| Script | Purpose |
|--------|---------|
| `web_scraper.pfk` | Fetch HTML fixture, parse table rows using string builtins |
| `json_config_loader.pfk` | Parse flat JSON, validate schema, report errors with `os.sleep_ms` |
| `matrix_ops.pfk` | Dense matrix algebra: multiply, transpose, determinant 3x3 trace pretty-printed output |
| `coroutine_pipeline.pfk` | Producer-consumer pipelines with coroutines and channel-style patterns |
| `cli_todo_app.pfk` | In-memory todo list CRUD aggregation summary stats |
| `data_pipeline.pfk` | CSV parsing aggregation sorting lerping clamping distance math |

Run any example:
```bash
./pfk examples/<script>.pfk
```

## Speed notes

- Bytecode VM; constant folding at compile time (literal `+ - * / % ^` chains
  are evaluated ahead of time)
- String interning via FNV-1a, length stored alongside the buffer (no hidden
  `strlen` on hot paths)
- Goroutine pool is lazy, defaults to **one** idle-sleeping OS worker on
  phones; `PFK_GO_POOL_SIZE` (capped at `min(8, nproc)`) and
  `PFK_GO_IDLE_SLEEP` (default 10 ms) tune concurrency without extra heat
- Web module is inline-callback — no per-request pthreads
- Default `-O2`; `make fast` unlocks `-Ofast -flto -march=native`

## License

Public domain.
