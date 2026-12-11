# PFK CLI & Build Guide

Everything you need to **build, run, test, and tune** PFK. New to the
language? Start with the [README](../README.md) and
[`docs/SYNTAX.md`](SYNTAX.md).

## In 30 seconds

```sh
make                     # build ./pfk
make test                # fast suite (no subprocesses, safe anywhere)
./pfk myscript.pfk
./pfk -e 'print(2 ^ 10)'
```

## Contents

- [Build](#build)
- [CLI](#cli)
- [Tests](#tests) · [test-slow](#tests)
- [Bytecode files](#bytecode-files)
- [Known limitations](#known-limitations)
- [Heat / performance knobs](#heat--performance-knobs)
- [Trace / debug flags](#trace--debug-flags)

## Build

```sh
make            # parallel -O2 build of ./pfk (default)
make quick      # incremental rebuild (re-links only changed files)
make rebuild    # clean + parallel rebuild
make phone      # smallest build: -Os (Termux-friendly)
make slim       # excludes web + ai modules for a lean binary
make fast       # -Ofast -flto -march=native (desktop; use sparingly)
make clean
make test       # fast suite; make test-slow for the heavier ones
```

Flags default to `-O2 -Wall -Wextra -std=c11`. Override with:

```sh
make CFLAGS="-O3" CC=gcc
```

> The Makefile always builds with `-j$(nproc)`. The original "stuck
> serial build" on Termux was a single-core link of ~20 objects; the
> parallel build finishes in seconds.

## CLI

```
Usage: pfk [options] [script.pfk | script.pfkc ...]

Options:
  -e code            run an inline snippet
  -                  read a script from stdin
  -c file [-o out]   compile file to bytecode (default out: file.pfkc)
  -v, --version      print version and exit
  -h, --help         show help
```

Examples:

```sh
./pfk tests/test.pfk
./pfk -e 'print(2^10)'
echo 'print(1+2)' | ./pfk -
./pfk -c script.pfk            # -> script.pfkc (alias: --compile)
./pfk script.pfkc
./pfk --version
```

### Interactive REPL (optional)

```sh
./pfk
> print("hello")
hello
> quit
```

In an output-only sandbox session, prefer `make test` or file arguments.

## Tests

`make test` runs every asserted test file under `tests/` with stdin
closed, streaming each script's output to the terminal. No interactive
input is required.

The asserted test suite:

| File | Covers |
|------|--------|
| `tests/test.pfk` | stable-core demo: locals, arithmetic, print |
| `tests/test_powmod.pfk` | power + modulo operators |
| `tests/test_if.pfk` | `if` / `elseif` / `else` |
| `tests/test_math.pfk` | `math` stdlib |
| `tests/test_string.pfk` | `string` stdlib |
| `tests/test_logical.pfk` | `and` / `or` / `not` |
| `tests/test_locals.pfk` | local reassignment & read-back |
| `tests/test_calls.pfk` | function definitions and calls |
| `tests/test_go.pfk` | goroutine + channel smoke test |
| `tests/test_universal.pfk` | universal-syntax aliases (`let`, `fn`, `match`, `goroutine`, `chan`, Python colons) |
| `tests/test_ai.pfk` | AI / dev-tool primitive smoke test |
| `tests/test_web.pfk` | web-server module: `web.listen` / `web.stop` |
| `tests/test_fast.pfk` | fast-numeric / tight-loop smoke test |
| `tests/test_stdlib.pfk` | string.sub/rep/format, table.insert/remove/concat, unpack |
| `tests/test_genfor.pfk` | generic for with pairs/ipairs/custom iterators, break, nesting |
| `tests/test_ops.pfk` | `//`, `%`, string comparison, tonumber, string.find, next |
| `tests/test_pcall.pfk` | pcall/xpcall/error/assert, runtime errors, overflow guard |
| `tests/test_methods.pfk` | `function a.b()`, `obj:m()`, string methods |
| `tests/test_require.pfk` | require/package.loaded/cycles, dofile, load (uses `tests/mods/`) |
| `tests/test_bytecode.pfk` | `pfk -c` bytecode compile, dofile/load of `.pfkc`, corrupt-file rejection |
| `tests/test_closures.pfk` | closures/upvalues, nested functions, capture-by-local |
| `tests/test_loops.pfk` | while / for / repeat loop behaviour |
| `tests/test_regress.pfk` | regression cases for past bugs |
| `tests/test_newbuiltins.pfk` | new stdlib: string.reverse/trim/…, table.pack/has/clear, math.deg/rad/clamp |
| `tests/test_syntax2.pfk` | lambda `fn(x)=>expr`, `:=` short assign, `elif` |
| `tests/test_more_builtins.pfk` | assert-based verification of every new builtin and alias |

Run any test on its own, no `make test` needed:
`./pfk tests/test_pcall.pfk </dev/null` (prints `ALL ... OK` and exits 0 when every check passes).

Ad-hoc probes live under `tests/_*.pfk` (git-ignored) and are not part
of `make test`.

### Heavier tests (`make test-slow`)

`make test` deliberately skips anything slow, blocking, or subprocess-y.
Opt into the full suite when you can tolerate a few bounded seconds:

```sh
make test-slow   # test_go, test_universal, test_ai, test_web, test_fast, test_execute
```

Each file is wrapped in `timeout 60`, so a hang becomes a failure, not a
stuck terminal.

## Known limitations

PFK is a deliberately small, experimental compiler. The following are
**work-in-progress** (may hang or mis-evaluate):

- Recursion is depth-guarded (2500 frames plus a C-stack byte budget).
  Going deeper raises a catchable "stack overflow" error. Tail calls
  are not optimized.
- `...` varargs are not supported yet.
- Metatables (`setmetatable` `__index` and similar) are not enforced
  by the VM yet. Strings have a built-in method lookup through
  `string`.
- `t[i] = v` **numeric-index assignment into an empty (`{}`) table is
  a silent no-op** (`#t` stays 0, `t[i]` stays `nil`). Use
  `table.insert(t, v)` to build arrays, or assign into a non-empty
  literal table. Dotted-field assignment (`t.x = 5`) works fine.
- Bytecode files are host-specific (int/double size and endianness are checked; mismatches are rejected).
- Pattern matching in `string.find` is plain substring only (no Lua
  patterns).

> Goroutine access to the shared global table is **now safe**: the
> shared `gtable` / string pool are serialized by a global
> `pfk_shared_state_lock` (held in `table_get` / `table_set` /
> `intern_string`), so a worker reading or writing globals no longer
> corrupts the shared structures.  The capture-locals (upvalue)
> pattern in `docs/SYNTAX.md` remains the *fastest* style, but it is
> no longer required for correctness.

The dependable, asserted subset (see `make test`):

- Globals, arithmetic, comparisons (`== ~= < <= > >=`), string
  concat (`..`)
- `print` and repeated local read-back
- Table-field calls / chaining — e.g. `local x = math.abs(-5)`,
  `tostring(true)`, `math.pi`
- `if` / `while` / `for` structure
- Coroutines and the channel ring-queue (`coro.chan.*`)
- Goroutine + channel smoke test (`test_go.pfk`)
- Web-server module bind/stop (`test_web.pfk`)
- Fast-numeric tight loops (`test_fast.pfk`)

> Note: PFK uses `#` as the string-length operator, so `#` is **not**
> a comment. Use `--` for line comments.

## Sandbox

```sh
make test
```

Streams all output; no terminal input after the command starts.

## Heat / performance knobs

| Knob | Default | Notes |
|------|---------|-------|
| `PFK_GO_POOL_SIZE` | 1 (cap `min(8, nproc)`) | Number of OS worker threads for goroutines/channels; pool is lazy (0 threads if no `go`) |
| `PFK_GO_IDLE_SLEEP` | 10 ms | Idle sleep between channel jobs; lowers heat. Set 0 to disable |
| `coro.sleep` | clamped to 60 s | Prevents runaway sleeps |
| Web module | inline callback (no per-request pthreads) | Keeps the accept loop single-threaded |

On Termux, prefer the default `make` build (single worker, 10 ms idle
sleep, `-O2`). Use `make phone` for an extra-small `-Os` binary, and
`make fast` on a desktop when you need `-Ofast -flto` for tight
numeric loops.

## Trace / debug flags

Set these to inspect runtime behaviour without code changes:

| Env var | Effect |
|---------|--------|
| `PFK_TRACE_CALL` | log every C-function call |
| `PFK_TRACE_GO` | log goroutine job staging (args/tags) |
| `PFK_TRACE_VM` | trace every VM opcode |
| `PFK_TRACE_LOCAL` | log local/temp register allocation in the compiler |
| `PFK_TRACE_AI` | log ai.set/ai.get accesses |
| `PFK_DUMP` | dump the generated bytecode of the last chunk |

## Bytecode files

```sh
./pfk -c script.pfk              # writes script.pfkc
./pfk -c script.pfk -o out.pfkc  # explicit output
./pfk out.pfkc                   # run precompiled chunk
```

`dofile`, `require` (when the resolved file is bytecode) and `load` accept
bytecode too — files are detected by the `\x1bPFK` magic header. The loader
validates the header (format version, int/double/instruction sizes,
endianness), bounds-checks every length, and verifies opcodes and
constant/prototype/upvalue indices; corrupt or truncated files fail with
a clean error instead of crashing.

`io.open(path, mode)` now honours `mode` (`r`, `w`, `a`, with `+`/`b`), and
`io.read(f, fmt)` supports `"l"`, `"L"`, `"a"` and a byte count;
`io.write(f, ...)` actually writes its arguments.
