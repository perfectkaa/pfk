# PFK CLI & Build Guide

## Build

```sh
make            # builds ./pfk
make clean
make test       # runs tests/test*.lua and tests/test.pfk, streams output
```

Flags default to `-O2 -Wall -Wextra -std=c11`. Override with:

```sh
make CFLAGS="-O3" CC=gcc
```

## CLI

```
Usage: pfk [options] [file [args ...]]

Options:
  -e "code"      evaluate a PFK snippet
  -             read script from stdin
  -v, --version  print version and exit
  -h, --help     show help
```

Examples:

```sh
./pfk tests/test1.lua
./pfk -e 'print(2^10)'
echo 'print(1+2)' | ./pfk -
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

`make test` runs every `tests/test*.lua` **and** `tests/test.pfk` with
`stdin` closed, streaming each script's output to the terminal. No
interactive input is required.

- `tests/test.pfk` — verified-core demonstration (arithmetic, comparisons,
  concatenation, `print`).
- `tests/probe.pfk` — locals, functions, loops, tables.
- `tests/_ident.pfk` — local-variable read-back regression.
- `tests/test1.lua`, `tests/test2.lua` — broader coverage.

## Known limitations

PFK is a deliberately small, experimental compiler. The following are
**work-in-progress** (may hang or mis-evaluate):

- Loop bodies that reference loop-local variables
- Recursive function calls
- Multi-value `local` declarations

The dependable, fully-tested subset (see `make test`):

- Globals, arithmetic, comparisons (`== ~= < <= > >=`), string concat (`..`)
- `print` and repeated local read-back
- **Table-field calls / chaining** — e.g. `local x = math.abs(-5)`,
  `tostring(true)`, `math.pi` (field access + call now threads results)
- `if/while/for` structure

> Note: PFK uses `#` as the string-length operator, so `#` is **not** a
> comment. Use `--` for line comments.

## Sandbox

```sh
make test
```

Streams all output; no terminal input after the command starts.
