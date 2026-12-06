# PFK

PFK is a small, fast, embeddable scripting language implemented in clean C11.
It compiles source to bytecode and runs it on a compact stack VM, and ships
with a CLI, standard libraries, and a C API for embedding.

## Why PFK

- **Small & fast** — compact C11 core, `-O2`, bytecode VM.
- **Easy to embed** — single public header (`include/lua.h`), stable `lua_*` API
  plus a thin `pfk_*` convenience layer.
- **File-based tests** — `make test` runs scripts from files and streams
  output directly, so a one-shot (output-only, no terminal input) sandbox
  session can verify everything.
- **Docs included** — `docs/SYNTAX.md`, `docs/USAGE.md`, `docs/EMBED.md`.

> **Status.** PFK is an experimental, deliberately minimal compiler. Its
> **stable core** is expression evaluation: arithmetic, comparison, string
> concatenation, `print`, and global assignment. Larger constructs
> (multi-statement `local` read-back, loop bodies, table/stdlib access,
> function calls) are still being hardened — see `docs/USAGE.md` →
> "Known limitations".

## Building

```sh
make            # builds ./pfk
make test       # runs tests/test*.lua and prints output directly
make clean
```

Requirements: a C11 compiler (`cc`/`gcc`/`clang`) and `libm`.

## Using the CLI

```sh
./pfk tests/test1.lua        # run a script file, print its output
./pfk -e 'print(1+2)'        # evaluate a snippet
./pfk --version              # print version
./pfk                        # interactive REPL (optional)
```

The test suite is intentionally file-based: `make test` runs each script and
streams the output to the terminal so a sandbox (one-shot, output-only) session
can verify everything without needing to type input.

## PFK Script Syntax (simplified reference)

PFK keeps a Lua-like syntax. Full reference and feature-status matrix:
`docs/SYNTAX.md`.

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

### Experimental (accepted, still being hardened)

`local` variables, `if`/`while`/`for` control flow, functions, tables, and
the standard-library helpers are accepted by the parser but are not yet
reliable. See `docs/USAGE.md` for the precise known-limitation list.

### Standard libraries (present, unverified)

`string`, `table`, `math`, `os`, `io`, `coroutine`, `utf8`, `debug` are
registered on every state. Calling them through table-field syntax
(e.g. `string.upper(...)`) depends on the still-in-progress table access,
so treat these as experimental.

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
PLAN.md
PROGRESS.md
include/
  lua.h        # public C API (PFK + legacy lua_ names)
  lcore.h      # internal value/VTable definitions
  llex.h       # lexer definitions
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
  lutf8lib.c   # utf8
  ldebuglib.c  # debug
  lmain.c      # CLI entry point
tests/
  test.pfk     # stable-core demonstration (file-based, no terminal input)
  test1.lua    # core language tests
  test2.lua    # standard library tests
docs/
  SYNTAX.md    # PFK simplified-syntax reference
  EMBED.md     # C embedding guide
  USAGE.md     # CLI usage & build guide
```

## Speed notes

- Bytecode VM with stack dispatch; no per-call allocation on hot paths.
- String interning via FNV-1a hash.
- `-O2` build; table arrays grow by doubling.
- Avoids `strlen` on hot string paths (lengths stored alongside strings).

## License

Public domain.
