# PFK Script Syntax (Simplified Reference)

PFK is a small, Lua-like scripting language. The syntax below is the
*everyday* subset you actually use; each item is marked with its
reliability so you know what is safe to rely on.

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
| Logical | `and`  `or`  `not` | ⚠️ |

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
end                   -- if / elseif / else / end               ⚠️

while cond do
  ...
end                   -- while loop                            ⚠️

for i = 1, 10 do
  ...
end                   -- numeric for loop                       ⚠️
```

```pfk
function f(a, b)
  return a + b
end
f(2, 3)               -- define + call a function                ⚠️
```

```pfk
local t = { 1, 2, 3, name = "v" }
t[1]                  -- index a table                            ⚠️
t.name                -- named field                                ✅
math.abs(-5)          -- table-field call / chaining               ✅
local r = math.pi     -- read a stdlib field into a local          ✅
```

> `#` is the **string-length** operator in PFK, not a comment.
> Use `--` for line comments. `~=` is the not-equal operator
> (`!=` is accepted as an alias).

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
  break repeat until and or not in`
- **Literals**: numbers, strings, `true`, `false`, `nil`
- **Operators**: `+ - * / % ^ == ~= < <= > >= .. and or not`
- **Punctuation**: `( ) { } [ ] , ; : .`
