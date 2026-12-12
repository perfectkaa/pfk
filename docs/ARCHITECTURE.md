# PFK Architecture

Internal design notes for the PFK runtime. This file is for
contributors; end users should start with `README.md`,
`docs/SYNTAX.md` and `docs/USAGE.md`.

## Module map

```
include/lua.h        public C API (lua_* + pfk_* convenience layer)
include/lcore.h      internal object model: TValue, T_Table, Proto, OpCode
include/llex.h       lexer token kinds + operator codes (LOP_*)
include/lprefix.h    build-time version / compat macros

src/lstate.c         state lifecycle, allocator, string interning
src/ltable.c         table get/set/len (array part + open-addressing hash)
src/llex.c           lexer (single-pass, no token buffer)
src/lcompile.c       recursive-descent parser + bytecode generator + constant folding
src/ldump.c          bytecode dump/undump (.pfkc): versioned header, bounds-checked loader
src/lvm.c            bytecode VM + shared M:N goroutine worker pool
src/lapi.c           public lua_* / pfk_* API implementation
src/lbaselib.c       base lib: print, pcall, pairs, type, tostring, ...
src/lstrlib.c        string.*
src/lmathlib.c       math.*
src/ltablib.c        table.*
src/loslib.c         os.*
src/lbiolib.c        io.*
src/lcorolib.c       coroutine.* (single-threaded coroutines)
src/lcoro2.c         go / coro / chan modules (M:N pool + ring channels)
src/lutf8lib.c       utf8.*
src/ldebuglib.c      debug.* (limited)
src/lai.c            ai.*  — tensor / tiny-ML primitives
src/lweb.c           web.*  — HTTP server module
src/lmain.c          CLI entry point (REPL + file + -e + stdin)
```

## Bytecode

32-bit words, small opcode set (see `include/lcore.h` → `OpCode`):

- ABC form : `op(8) A(8) B(9) C(9)`
- ABx form : `op(8) A(8) sBx(14) [unused(2)]`

Branch targets are **absolute instruction indices**, sign-extended by
the VM (`signext_sbx` / `signext_sc` in `lvm.c`). The compiler clamps
targets to the representable range; out-of-range branches degrade to a
forward jump to 0.

## Compiler notes

- Constant folding: literal arithmetic chains (`2 * 3 + 4`, unary `-5`) are
  evaluated at compile time when both operands are immediates in the right
  registers. Division/modulo by zero and inf/NaN results are left unfolded
  so runtime semantics are preserved. Covered by tests/kfold.pfk.

- .pfkc format (src/ldump.c): `\x1bPFK` magic + format version + int/double/instruction
  sizes + endianness probes. The loader rejects truncated, corrupt, or
  host-mismatched files with a clean error.
## Register model

The top-level chunk runs with `reg_base = PFK_CSTAGE` (= 64, see
`include/lcore.h`), so its persistent locals occupy
`[PFK_CSTAGE .. PFK_CSTAGE+n)`. This is deliberate: C built-in
functions read/write the absolute low stack slots `[0 .. top)` for
their arguments/results, and keeping chunk locals well above that
region prevents any collision.

Persistent locals and temporaries share ONE monotonically-increasing
register pool (`c->freereg` in `lcompile.c`). Locals reserve a slot by
bumping the pool; temps allocate from the same pool, so an in-flight
temp can never reuse a live local's register. At every top-level
statement boundary, `recycle_temps()` reclaims the temp high-water back
to just past the live local region, keeping register numbers bounded.

## Goroutine pool (M:N)

`lvm.c` owns a single shared pool of N OS worker threads:

- N = `PFK_GO_POOL_SIZE` (default 1 for phone/heat safety, capped at
  `min(8, nproc)`); the pool is created **lazily** on the first `go`,
  so a program that never spawns a goroutine creates zero threads.
- Jobs are enqueued on a 4096-slot FIFO ring; workers block on a
  condvar when idle.
- Idle workers sleep `PFK_GO_IDLE_SLEEP` ms (default 10) between jobs
  instead of spinning.
- `coro.sleep(ms)` is clamped to 60 s so a mis-written script cannot
  hold a worker (and heat the SoC) for minutes.
- `pfk_go_shutdown()` (called from `lua_close`) closes the queue,
  joins the workers, and frees the worker stacks **before** the shared
  `gtable`/`strpool` are freed, preventing use-after-free.
- The `web` module handles HTTP requests on the same pool
  (`pfk_go_run_on_worker`); no per-request `pthread_create`.

## Tables & strings

- `T_Table` = dense 1-based array part + open-addressing hash part
  (power-of-two size, linear probing). The array part grows by
  doubling; the hash part rehashes when full.
- Strings are **interned** in a per-state FNV-1a hash table with a
  stable identity (`T_String *`), so `==` on strings is a pointer
  compare. String length is stored alongside the buffer, avoiding
  `strlen` on hot paths.

## Embedding surface

Public API: `include/lua.h`. Two layers:

1. `lua_*` — a stable subset of the Lua 5.4 public API.
2. `pfk_*` — thin convenience wrappers (`pfkL_newstate`,
   `pfk_call_string`, `pfk_register_cfunction`, `pfk_dofile`).

See `docs/EMBED.md` for examples.

## Examples Directory

The `examples/` folder contains runnable PFK scripts:

- `web_scraper.pfk` — HTML table parsing with string builtins
- `json_config_loader.pfk` — JSON parse + schema validation + `os.sleep_ms`
- `matrix_ops.pfk` — 3x3 matrix multiply, transpose, determinant, trace, pretty-print
- `coroutine_pipeline.pfk` — producer/consumer with coroutines
- `cli_todo_app.pfk` — in-memory todo CRUD + aggregation
- `data_pipeline.pfk` — CSV parsing, sorting, `math.lerp/dist/sign/round/clamp`

Run: `./pfk examples/<script>.pfk`
