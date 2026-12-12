# Builtin reference

PFK exposes its standard libraries as ordinary tables in the global
environment. A *builtin* is a C function registered under a library table
(`string`, `table`, `math`, `os`, ...); calling it follows the same
call path as a script-defined function, with arguments on the VM stack.

Terminology used across the documentation:

| Term | Meaning |
|------|---------|
| VM (virtual machine) | The bytecode interpreter loop (`src/core/lvm.c`). |
| Runtime | The interpreter as a whole: VM, compiler, standard libraries. |
| Closure / upvalue | A function value together with the variables it captures. |
| Builtin | A C-implemented function registered in a library table. |
| Interning | Deduplicating strings so equal contents share one object. |

## string

| Function | Behaviour |
|----------|-----------|
| `string.len(s)` | Length in bytes. |
| `string.sub(s, i [, j])` | Substring; negative indexes count from the end. |
| `string.byte(s [, i [, j]])` | Byte values in the range. |
| `string.char(...)` | Build a string from byte values. |
| `string.rep(s, n)` | `s` repeated `n` times (capped at 64 MiB). |
| `string.lower(s)` / `string.upper(s)` | Case folding (first 511 bytes). |
| `string.find(s, pat [, init])` | Plain search; returns start, end, match or `nil`. |
| `string.contains(s, sub)` | `true` when `sub` occurs in `s`. **New.** |
| `string.count(s, sub)` | Number of non-overlapping occurrences. **New.** |
| `string.format(fmt, ...)` | C-style `%d %f %s %x ...` formatting. |
| `string.gsub(s, pat, repl)` | Replace all plain occurrences; returns text + count. |
| `string.reverse(s)` | Reversed copy. |
| `string.trim(s)` | Strip ASCII whitespace. |
| `string.startswith(s, p)` / `string.endswith(s, p)` | Prefix / suffix test. |
| `string.split(s, sep)` | Array of fields; empty `sep` splits per byte. **New.** |
| `string.join(t, sep)` | Join array elements (strings/numbers) with `sep`. **New.** |
| `string.dump` / `string.undump` | Serialise / restore a function. |
| `string.base64` / `string.base64decode` | Base64 encode / decode. |
| `string.hex` / `string.hexdecode` | Hex encode / decode. |
| `string.escape` / `string.unescape` | Byte escaping round-trip. |
| `string.sha256` / `string.md5` / `string.crc32` / `string.crc32b` | Digests. |
| `string.xencode`, `string.rot`, `string.cipher`, `string.encrypt`, `string.decrypt` | Toy ciphers for demos/tests. |

Methods also work through the string metatable: `("x"):upper()`.

## table

| Function | Behaviour |
|----------|-----------|
| `table.insert(t [, pos], v)` | Append (or insert at `pos`). |
| `table.remove(t [, pos])` | Remove and return an element. |
| `table.concat(t [, sep])` | Concatenate array elements. |
| `table.sort(t)` | In-place sort. |
| `table.pack(...)` | Pack arguments into an array. |
| `table.has(t, v)` | Membership test. |
| `table.clear(t)` | Empty the table. |
| `table.keys(t)` / `table.values(t)` | Key / value arrays. |
| `table.filter(t)` | Keep truthy array elements. |
| `table.map(t, keys)` | `{t[keys[i]]}` lookup projection. |
| `table.find(t, v)` | 1-based index of `v`, or `nil`. **New.** |
| `table.sum(t)` | Sum of the numeric array elements. **New.** |
| `table.minmax(t)` | Minimum and maximum numeric elements (two returns). **New.** |

## math

Core functions: `abs ceil floor sqrt sin cos tan asin acos atan atan2 exp
log log10 pow mod fmod max min random randomseed deg rad clamp gcd lcm
isinteger`, plus constants `pi huge inf tau`.

| Function | Behaviour |
|----------|-----------|
| `math.lerp(a, b, t)` | `a + (b - a) * t`. **New.** |
| `math.dist(x1, y1, x2, y2)` | Euclidean distance. **New.** |
| `math.sign(x)` | `-1`, `0` or `1`. **New.** |
| `math.round(x [, digits])` | Round half-up at `digits` decimal places. **New.** |

## os

| Function | Behaviour |
|----------|-----------|
| `os.clock` / `os.time` / `os.date` | Time sources. |
| `os.exit([code])` | Terminate the process. |
| `os.now()` | Current time in seconds. |
| `os.sleep(seconds)` | Block for `seconds` (fractional allowed). |
| `os.sleep_ms(ms)` | Block for `ms` milliseconds. **New.** |
| `os.hostname()` / `os.getcwd()` | Host / working directory. |

## Performance notes

- `OP_CONCAT` fast path: string+string concatenation allocates exactly
  `len(left) + len(right) + 1` bytes instead of a fixed 1 KiB buffer
  (`src/core/lvm.c`), so long concatenations neither truncate nor overcopy.
- String equality in table keys compares contents when pointers differ,
  and the string key hash is recomputed with FNV-1a (`src/compiler/lstate.c`),
  keeping hash lookups consistent regardless of which interned copy of a
  string is used as a key.
- `string.split` / `string.join` / `string.count` scan with `memcmp` and a
  single growing output buffer; no intermediate per-byte allocations.

See `docs/SYNTAX.md` for the language grammar and `docs/USAGE.md` for
embedding and command-line usage.
