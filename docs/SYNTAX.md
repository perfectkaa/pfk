# PFK Script Syntax — Reference

Everyday syntax for PFK, marked with how reliable each piece is. If you want
the *full* standard-library API with examples, jump to
[Standard library](#standard-library).

> **How to read the markers**
> - ✅ stable, safe to use today
> - ⚠️ accepted by the parser, still being hardened
> - 🔬 experimental
>
> PFK is Lua-flavoured: if you know Lua 5.4, most of this will look familiar.
> `#` is the **string-length operator**, not a comment — comments use `--`.

---

## Quick start

```pfk
-- hello.pfk
local name = "PFK"
print("hello, " .. name)

local squares = {}
for i = 1, 5 do
  table.insert(squares, i * i)
end
print(table.concat(squares, ", "))    -- 1, 4, 9, 16, 25

local add = fn(a, b) => a + b         -- one-line lambda
print(add(2, 3))
```

Run it with `./pfk hello.pfk` (or `./pfk -e 'print(1+2)'` for one-liners).

---

## Literals

```pfk
nil                        -- no value
true, false                -- booleans
1, 3.14, 1e3              -- numbers (64-bit double)
"hello", 'hi'             -- strings (double or single quotes)
```

### String escapes ✅

| Escape | Meaning |
|--------|---------|
| `\n` | newline |
| `\t` | tab |
| `\r` | carriage return |
| `\0` | NUL byte |
| `\a` `\b` `\f` `\v` | bell / backspace / form-feed / vertical tab |
| `\\` | literal backslash |
| `\"` `\'` | literal quote |

Unknown escapes keep the character after the backslash (`\z` → `z`) and never
crash the parser.

## Operators

| Group | Operators | Status |
|-------|-----------|--------|
| Power | `^` | ✅ (constant-folded at compile time when both sides are literals) |
| Unary | `-`  `not`  `#` (length) | ✅ |
| Mult/div/mod | `*`  `/`  `%`  `//` (floor division) | ✅ |
| Add/sub | `+`  `-` | ✅ |
| Concat | `..` | ✅ |
| Comparisons | `==` `~=` (`!=` alias) `<` `<=` `>` `>=` | ✅ (strings compare lexicographically) |
| Logical | `and`  `or`  `not` | ✅ |

Chained operators work: `1 + 2 + 3`, `4 * 5 / 2 + 1`.

## Statements

```pfk
x = 41                  -- global assignment          ✅
local y = 5             -- local variable              ✅
y = 7                   -- reassign a local            ✅
print(x, "and", y)      -- tab-separated output        ✅
```

### Control flow

```pfk
if cond then
  ...
elseif cond2 then
  ...
else
  ...
end                     -- ✅  (also: `elif` alias, Python-style `if cond:` form)

while cond do
  ...
  break                 -- ✅
end

for i = 1, 10 do        -- numeric for: start, stop, step (step may be negative) ✅
  print(i)
end

for k, v in pairs(t) do -- generic for with pairs / ipairs / custom iterator ✅
  print(k, v)
end

repeat
  ...
until cond              -- ✅
```

### Functions

```pfk
function f(a, b)
  return a + b
end
f(2, 3)

local a, b = f(2, 3)    -- multi-value local           ✅

local function fact(n)   -- recursive local (params bound) ✅
  if n <= 1 then return 1 end
  return n * fact(n - 1)
end

-- lambdas (new sugar)
local sq = fn(x) => x * x          -- =>  or ->  arrow
local add2 = fn(a, b) -> a + b
local greet = fn(name) => "hi " .. name
greet("world")

-- closures capture locals as upvalues ✅
local function make_counter()
  local n = 0
  return fn() => n                -- read the upvalue
end
```

### Tables

```pfk
local t = { 1, 2, 3, name = "v" }
t[1]                  -- index                          ✅
t.name                -- named field (dot or [] with string) ✅
math.abs(-5)          -- table-field call / chaining      ✅
local r = math.pi     -- read stdlib field into a local   ✅
t["name"] = "x"      -- dotted-field assignment            ✅
#t                    -- length (array part)              ✅
-- ⚠️ known limit: t[i] = v into an EMPTY table silently does
-- nothing; build arrays with table.insert(t, v) instead.
```

### Modules

```pfk
local m = require("mymod")   -- cached in package.loaded, cycle-safe ✅
dofile("other.pfk")          -- runs a file in a new environment     ✅
local fn, err = load(code)   -- compile a string (or .pfkc bytes)   ✅
```

---

## Universal-syntax aliases

Sugar on top of the Lua core — mix freely. Reliability matches the feature
they lower to.

| Alias | Maps to | Status |
|-------|---------|--------|
| `let x = ...` | `local x = ...` | ✅ Rust/JS-style local |
| `name := expr` | `local name = expr` | ✅ short local assign (statement start only) |
| `fn name(args) ... end` | function declaration | ✅ real closures (upvalues) |
| `fn(a, b) => expr` / `fn(a) -> expr` | single-expression function | ✅ lambda sugar |
| `elif cond` | `elseif cond` | ✅ C/Python alias |
| `match expr { a => s, b => s }` | `if expr == a ... end` chain | ⚠️ equality dispatch |
| `if cond:` / `while cond:` | Python-style block openers, closed by `end` | ✅ |
| `goroutine(function() ... end)` | `coro.spawn` + shared worker pool | ✅ thread-safe (shared-state lock) |
| `coro.chan.new() / .send(c,v) / .recv(c) / .close(c)` | ring-queue channel API | ✅ |

Minimal universal-style program:

```pfk
let x = 40
fn add(a, b)
  return a + b
end
match 2 {
  1 => print("one"),
  2 => print("two")
}
```

## Goroutine / channel pattern

Goroutine bodies that **read or write globals** are safe: the shared
`gtable` / string pool are serialized by a global shared-state lock. The
capture-locals (upvalue) pattern remains the *recommended* style (cheaper, no
lock on the hot path):

```pfk
local chan_mod = coro.chan
local done = chan_mod.new()
local send_fn = chan_mod.send

goroutine(function()
  send_fn(done, 1)
end)
local v = chan_mod.recv(done)
```

The worker pool is **lazy**: a program that never calls `go` creates zero OS
threads. Default is one worker with a 10 ms idle sleep (phone-heat friendly).
Raise it with `PFK_GO_POOL_SIZE` (capped at `min(8, nproc)`) and tune
`PFK_GO_IDLE_SLEEP` (0 disables).

---

## Standard library

Full module reference. "New" marks additions in the latest release.

### `string`

| Function | New? | Notes / example |
|----------|------|-----------------|
| `string.len(s)` | | `#"abc"` is also `3` |
| `string.sub(s, i, j)` | | negative / out-of-range indices clamped |
| `string.byte(s, i)` | | ASCII/UTF-8 code |
| `string.rep(s, n)` | | repeats n times |
| `string.format(fmt, ...)` | | Lua-correct `%d %s %f` style |
| `string.find(s, pat)` | | plain substring (no Lua patterns) |
| `string.gsub(s, from, to)` | | global replace |
| `string.upper(s)` / `string.lower(s)` | | case |
| `string.reverse(s)` | new | `("hello"):reverse()` → `"olleh"` |
| `string.trim(s)` | new | strips leading/trailing whitespace |
| `string.startswith(s, p)` | new | returns true/false |
| `string.endswith(s, p)` | new | returns true/false |
| `string.dump(s, fmt)` | new | `fmt`: `"base64"` (default) / `"hex"` / `"utf8"` — encode to safe text |
| `string.undump(s, fmt)` | new | decode `dump` output; default `base64` |
| `string.base64(s)` / `string.base64decode(s)` | new | base64 encode / decode |
| `string.hex(s)` / `string.hexdecode(s)` | new | lowercase hex encode / decode |
| `string.escape(s)` / `string.unescape(s)` | new | `\u00XX` escape non-ASCII; decode `\uXXXX` + common escapes |
| `string.sha256(s)` | new | 64-char hex SHA-256 digest (full implementation) |
| `string.md5(s)` | new | 32-char hex MD5 digest (full implementation) |
| `string.crc32(s)` | new | CRC-32 (IEEE 802.3), returns number |
| `string.crc32b(s, seed)` | new | CRC-32 with custom initial value |
| `string.fnv1a(s)` | new | FNV-1a 32-bit hash, fast, good for checksums |
| `string.xorkey(s, key)` | new | byte-wise XOR, key repeats; round-trip by calling again |
| `string.aeslike(s, key)` | new | AES-style block XOR stream (toy cipher, demo use) |
| `string.encrypt(s, key)` / `string.decrypt(s, key)` | new | base64(xorkey(s, key)) / xorkey(base64decode(s), key) |

Method-style works too: `s:upper()`, `("x"):rep(3)`.

### `crypto` + top-level `Encrypt` / `EncryptFile` / `LoadEncrypt`

Custom-hash stream cipher built on the built-in SHA-256 (no external deps).
Wire format v4 (obfuscated plain text): `[PFK]` prefix followed by hex
tokens where:
- real bytes are XOR'd with a per-key salt
- decoy tokens are interspersed at 1-per-32-byte ratio
- the layout is deterministic per key

A decoder without the correct key cannot recover the plaintext — wrong
salt produces garbage, not a recoverable stream. Legacy v1 (base64) and
v2 (raw binary) ciphertexts are still accepted.
**Deterministic** — same key + plaintext always yields the same
ciphertext. Wrong key or tampered data → `nil` plus a message, never
garbage plaintext. It is an obfuscation helper, **not** AEAD; do not use
it for real security.

| Function | Notes / example |
|----------|-----------------|
| `Encrypt(str, [key])` | global; key defaults to `"pfk"`; returns `[PFK][xHH]...` text ciphertext |
| `Decrypt(str, [key])` | global; inverse of `Encrypt`; `nil, msg` on bad key/data |
| `EncryptFile(path, [key])` | global; encrypts a whole file -> `[PFK][xHH]...` text ciphertext |
| `DecryptFile(path, [key])` | global; decrypts a file written with `EncryptFile` |
| `LoadEncrypt(strOrPath, [key])` | global; decrypts a ciphertext **string**, or treats the arg as a **path** to a ciphertext file (auto-detected) |
| `crypto.encrypt` / `crypto.decrypt` / `crypto.encryptfile` / `crypto.decryptfile` / `crypto.loadencrypt` | same functions, table form |

```
local secret = "s3cr3t"
local ct = Encrypt(secret)          -- "[PFK][xCB][x22][xFA]..." obfuscated
io.write(ct)                        -- save it anywhere
local back, err = LoadEncrypt(ct)   -- decrypt a string
assert(back == secret)

local big = EncryptFile("data.txt") -- whole file
print(LoadEncrypt(big))             -- back to plaintext
```

`LoadEncrypt("file.enc")` works on files containing `EncryptFile`/`Encrypt`
output; it is whitespace-tolerant (newlines between tokens OK).

### `table`

### `table`

| Function | New? | Notes / example |
|----------|------|-----------------|
| `table.insert(t, [pos,] v)` | | append or at pos |
| `table.remove(t, pos)` | | remove (default: last) |
| `table.concat(t, sep, i, j)` | | `table.concat({1,2,3}, ", ")` → `"1, 2, 3"` |
| `table.unpack(t, i, j)` | | multi-value for locals/returns |
| `table.sort(t, cmp)` | | in-place |
| `table.pack(...)` | new | returns `{ n = count, ... }` |
| `table.has(t, k)` | new | key existence check (true/false) |
| `table.clear(t)` | new | empties the table |
| `table.keys(t)` | new | array of all keys |
| `table.values(t)` | new | array of all values |
| `table.filter(t)` | new | array of truthy values only |
| `table.map(t, keys)` | new | `{t[k] for k in keys}` |

### `math`

| Function | New? | Notes |
|----------|------|-------|
| `math.abs / floor / ceil / sqrt / exp / log / log10` | | |
| `math.sin / cos / tan / asin / acos / atan / atan2` | | radians |
| `math.pow(x, y)` / `math.mod(a, b)` | | |
| `math.max / min(a, b, ...)` | | variadic |
| `math.random([min, max])`, `math.randomseed(n)` | | |
| `math.huge`, `math.inf`, `math.pi` | | constants |
| `math.deg(rad)` | new | radians → degrees |
| `math.rad(deg)` | new | degrees → radians |
| `math.clamp(x, lo, hi)` | new | pins x into [lo, hi]; `clamp(15, 0, 10)` → `10` |
| `math.tau` | new | 2π |
| `math.gcd(a, b)` | new | greatest common divisor |
| `math.lcm(a, b)` | new | least common multiple |
| `math.isinteger(x)` | new | true if x is a whole number |

Top-level aliases: `abs`, `deg`, `rad`, `clamp`, `gcd`, `lcm`.

### `os`

`os.time()`, `os.clock()`, `os.date([fmt, t])`, `os.execute(cmd)` (non-blocking
reap, 5 s default timeout), `os.remove`, `os.rename`, `os.tmpname()`,
`os.getenv(var)`, `os.setlocale(loc)`, `os.now()` (epoch seconds as float),
`os.sleep(secs)`, `os.hostname()`, `os.getcwd()`.

### base type checks (new)

`isnumber(v)`, `isstring(v)`, `isboolean(v)`, `isnil(v)`, `isfunction(v)`,
`istable(v)`, `shallowcopy(t)` (one-level table copy).

### `io`

| Function | Notes |
|----------|-------|
| `io.open(path, mode)` | `mode` now honoured: `"r"` `"w"` `"a"`, with optional `"+"`/`"b"` |
| `io.read(f, fmt)` | `"l"` line, `"L"` line-with-\n, `"a"` all, or a byte count |
| `io.write(f, ...)` | actually writes its arguments |
| `io.lines(f, ...)` | iterate lines |
| `io.input / io.output` | current streams |
| `io.close(f)` | |

### `coroutine` / `coro`

- `coroutine.create / resume / yield / status / wrap` — single-threaded fibers.
- `coro.go(fn)` — spawn on the M:N pool. `goroutine(fn)` is the sugar alias.
- `coro.sleep(ms)` — clamped to 60 s.
- `coro.chan.new() / send(c, v) / recv(c) / close(c)` — ring-queue channels.

### `utf8`

`utf8.len(s)`, `utf8.codepoint(s, pos)`, `utf8.char(code)` (new).

### `debug` (limited)

`debug.traceback()`, `debug.getinfo`, `debug.getlocal`, `debug.setlocal`,
`debug.getmetatable`, `debug.getupvalue`, `debug.setupvalue`,
`debug.sethook`, `debug.gethook`, `debug.collectgarbage`.

### `web`

`web.listen(port)` → handle · `web.stop(srv)` · `web.serve(srv, handler)`
· `web.route(method, path, fn)`. Loopback HTTP, inline callbacks, no
per-request threads.

### `ai`

`ai.tensor`, `ai.matmul`, `ai.softmax`, `ai.sigmoid`, `ai.relu`,
`ai.cross_entropy`, `ai.get` / `ai.set`. Numeric/ML primitives on the same VM.

### Top-level (base)

`print` `type` `tostring` `tonumber` `pcall` `xpcall` `assert` `error`
`select` `pairs` `ipairs` `next` `require` `dofile` `load` `loadstring`
`rawequal` `rawget` `rawset` `collectgarbage` `setmetatable`
`getmetatable` — plus the top-level aliases `abs` `deg` `rad` `clamp`.

---

## Token cheat-sheet

- **Keywords**: `local if then else elseif elif end while do for function return
  break repeat until and or not in let fn match goroutine go chan`
- **Literals**: numbers, strings, `true`, `false`, `nil`
- **Operators**: `+ - * / // % ^ == ~= != < <= > >= .. and or not`
- **Sugar**: `=>` `->` (lambda arrows) · `:=` (short local assign)
- **Punctuation**: `( ) { } [ ] , ; : .`

## Examples Directory

See the `examples/` folder for runnable scripts demonstrating language features and builtins:

```bash
./pfk examples/json_config_loader.pfk
./pfk examples/data_pipeline.pfk
./pfk examples/matrix_ops.pfk
```

Refer to [BUILTINS.md](BUILTINS.md) for the full standard library reference.
