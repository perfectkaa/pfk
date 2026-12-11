# PFK Script Syntax (Simplified Reference)

PFK is a small, Lua-like scripting language with optional "universal"
aliases (Rust `let`/`fn`/`match`, Go `goroutine`/`chan`, Python-style
`if:`/`while:` colons) that layer on top of the Lua core. The syntax
below is the *everyday* subset you actually use; each item is marked
with its reliability so you know what is safe to rely on.

> ✅ = stable, safe to use today.
> ⚠️ = accepted by the parser, still being hardened (may mis-evaluate).

## Literals

```pfk
nil                        -- no value
true, false               -- booleans
1, 3.14, 1e3             -- numbers (64-bit)
"hello", 'hi'            -- strings (double or single quotes)
```

### String escape sequences ✅

Inside string literals, these escapes are interpreted:

| Escape | Meaning |
|--------|---------|
| `\n` | newline |
| `\t` | tab |
| `\r` | carriage return |
| `\0` | NUL byte |
| `\a` `\b` `\f` `\v` | bell / backspace / form-feed / vertical tab |
| `\\` | literal backslash |
| `\"` `\'` | literal quote |

```pfk
print("a\tb")      -- a<TAB>b
print("line1\nline2")
print("say \"hi\"")  -- say "hi"
```

Unknown escapes keep the literal character after the backslash
(e.g. `\z` → `z`), so they never crash the parser.

## Operators

| Group | Operators | Status |
|-------|-----------|--------|
| Unary | `not`  `-`  `#` (length) | ✅ |
| Power | `^` | ✅ |
| Mult/div | `*`  `/`  `%` | ✅ |
| Add/sub | `+`  `-` | ✅ |
| Concat | `..` | ✅ |
| Comparisons | `==`  `~=`  `<`  `<=`  `>`  `>=` | ✅ |
| Logical | `and`  `or`  `not` | ✅ |

## Statements

```pfk
x = 41                -- global assignment                    ✅
local y = 5           -- local variable                        ✅
y = 7                 -- reassign a local                       ✅
print(x, "and", y)    -- print values (tab-separated)            ✅
```

```pfk
if cond then
  ...
elseif cond2 then
  ...
else
  ...
end                   -- if / elseif / else / end               ✅

while cond do
  ...
end                   -- while loop (with break)               ✅

for i = 1, 10 do
  ...
end                   -- numeric for loop (pre-test, ± step)   ✅
```

```pfk
function f(a, b)
  return a + b
end
f(2, 3)               -- define + call a function                ✅
local a, b = f(2, 3)    -- multi-value local                       ✅
local function fact(n)  -- recursive local function (params bound) ✅
  if n <= 1 then return 1 end
  return n * fact(n - 1)
end
```

```pfk
local t = { 1, 2, 3, name = "v" }
t[1]                  -- index a table                            ✅
t.name                -- named field                                ✅
math.abs(-5)          -- table-field call / chaining               ✅
local r = math.pi     -- read a stdlib field into a local          ✅
```

> `#` is the **string-length** operator in PFK, not a comment.
> Use `--` for line comments. `~=` is the not-equal operator
> (`!=` is accepted as an alias).

## Universal-syntax aliases (optional)

These are sugar on top of the Lua core and can be mixed freely with
it. They are accepted by the parser; reliability matches the feature
they lower to.

| Alias | Maps to | Notes |
|-------|---------|-------|
| `let x = ...` | `local x = ...` | Rust/JS-style local |
| `fn name(args) ... end` | function declaration | Real closures: stores to a visible local if one exists, else a global |
| `match expr { a => stmt, b => stmt }` | `if expr == a then ... end` chain | Rust-style equality dispatch |
| `if cond:` / `while cond:` (colon form) | same as `if cond then` / `while cond do` | Python-style block openers, closed by `end` |
| `fn(a, b) => expr` / `fn(a) -> expr` | `function(a,b) return expr end` | Lambda sugar: single-expression function, `=>` or `->` arrow |
| `name := expr` | `local name = expr` | Short local assign (Rust/JS-style), statement start only |
| `elif cond` | `elseif cond` | C/Python alias for `elseif` |
| `goroutine(function() ... end)` | `coro.spawn(...)` + shared worker pool | Go-style; pool is a single OS thread on phones by default |
| `coro.chan.new()` / `.send(c, v)` / `.recv(c)` / `.close(c)` | lcoro2 ring-queue channel API | Thread-safe when used with captured LOCALS (upvalues) |

```pfk
-- minimal universal-style program
let x = 40
fn add(a, b)
  return a + b
end
match 2 {
  1 => print("one"),
  2 => print("two")
}
goroutine(function()
  local c = coro.chan.new()
  c.send(1)
end)
```

## Goroutine / channel pattern

`goroutine` bodies that **read or write globals** are now safe: the
shared `gtable` / string pool are serialized by a global
`pfk_shared_state_lock` held around every `table_get` / `table_set` /
`intern_string` mutation, so concurrent workers cannot race the shared
structures.  The capture-locals (upvalue) pattern is still the
*recommended* style (it avoids the lock on the hot path and is cheaper
on phones), but reading/writing globals directly no longer corrupts
state.

```pfk
local chan_mod = coro.chan
local done = chan_mod.new()
local send_fn = chan_mod.send

goroutine(function()
  send_fn(done, 1)
end)
local v = chan_mod.recv(done)
```

The worker pool is created **lazily** and defaults to **one worker
thread** with a 10 ms idle sleep (phone-heat friendly). A program that
never calls `go` creates zero OS threads. Raise concurrency with
`PFK_GO_POOL_SIZE` (capped at `min(8, nproc)`) when you can tolerate the
extra heat, and tune `PFK_GO_IDLE_SLEEP` (default 10 ms, set 0 to
disable) for idle behaviour.

## Minimal, safe program

Everything in this block is stable:

```pfk
print("PFK demo")
print("sum =", 1 + 2 + 3)
print("pow =", 2 ^ 10)
print("cmp =", 5 > 3)
print("str =", "a" .. "b" .. "c")
result = 9 * 9
print("sq =", result)
```

Run it:

```sh
./pfk <file.pfk>
```

## Token cheat-sheet

- **Keywords**: `local if then else elseif end while do for function return
  break repeat until and or not in let fn match goroutine go chan`
- **Literals**: numbers, strings, `true`, `false`, `nil`
- **Operators**: `+ - * / % ^ == ~= < <= > >= .. and or not`
- **Sugar operators**: `=>` `->` `:=` (lambdas / short assign)
- **New keywords**: `elif` (alias for `elseif`), `fn` (lambda when followed by `(params) => expr`)
- **Punctuation**: `( ) { } [ ] , ; : .`
