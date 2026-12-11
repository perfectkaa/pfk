> **Status:** point-in-time audit snapshot — most findings have since been
> fixed. Read as history of the audit, not as the current code state.

# Audit — src/lcompile.c, src/llex.c, include/llex.h

Read-only code audit (no source files modified). Line numbers are from the
current tree; `~` = approximate within a few lines. Repros are `.pfk`
fragments; overflow repros marked "generated" need the stated repetition.
Encoding facts cited from include/lcore.h:144-159 (A=8 bits, B/C=9 bits,
sBx=14 bits, fields are shifted in unmasked by MAKE_ABC/MAKE_ABx).

## S1 — wrong results / hangs in ordinary programs

### 1. `and`/`or` always yield the left operand, never short-circuit
- Where: src/lcompile.c:~328-366 (`parse_or`, `parse_and`).
- Bug: the right operand's code is emitted *before* the conditional branch,
  and both paths fall through into `MOVE reg,left`. `parse_or`: IF(left
  false) jumps to `MOVE reg,left`; fall-through does `MOVE reg,right` then
  `MOVE reg,left`. `parse_and` is symmetric (NOT+IF, same fall-through).
  Result is therefore always `left`, and the right side always evaluates.
- Repro:
  ```pfk
  print(nil or 5)        -- expected 5, actual nil
  print(true and 7)      -- expected 7, actual true
  local t = nil
  print(t and t.x)       -- expected nil, no error; actual evaluates t.x on nil
  ```
- Fix: evaluate left; emit deciding-branch to END; only then emit right
  code; `MOVE reg,right`; patch END. Remove the pre-branch right code and
  the second (fall-through) move.

### 2. `parse_block` never consumes its terminator (`end`/`until`)
- Where: src/lcompile.c:~963-970 (loop breaks on `peek()==until` only);
  callers in `while`/`for`/`repeat`/`function`/`fn` never consume it either.
- Bugs:
  - `repeat`: after the body, `parse_expr` sees the unconsumed `until`,
    falls into the unknown-primary path, and gets nil — condition is
    always false, loop never ends.
  - Nested blocks: an inner leftover `end` immediately terminates the
    enclosing block.
- Repros:
  ```pfk
  local i = 0
  repeat i = i + 1 until i >= 3
  print(i)               -- expected 3; actual hangs
  ```
  ```pfk
  local i = 0
  while i < 2 do i = i + 1 for j = 1, 1 do end print(i) end
  -- expected prints 1 then 2; actual prints 2 once
  ```
- Fix: consume the terminator inside `parse_block` (stop set
  {ELSE, ELSEIF, END, UNTIL} as appropriate), and make `repeat` parse its
  condition only after consuming `until`.

### 3. `if` without `else` swallows the rest of the file; with `else` skips it
- Where: src/lcompile.c:~1036-1053; no `elseif` token in include/llex.h
  or src/llex.c.
- Bug: then-block is parsed with `until=T_ELSE`, so with no `else` it runs
  to EOF. With `else`, `ifidx` is patched to `end_then` = index of the
  JMP instruction itself, so a false condition jumps into that JMP and
  skips the else body.
- Repros:
  ```pfk
  if false then print(1) end print(2)        -- expected 2; actual nothing
  if false then print(1) else print(2) end   -- expected 2; actual nothing
  if x then ... elseif y then ... end         -- `elseif` lexes as T_NAME
  ```
- Fix: stop then-block on {ELSE, ELSEIF, END}; patch `ifidx` to
  `jmpidx+1` (else start) when an else exists; add `elseif` token + chain.

### 4. `break` is a no-op
- Where: src/lcompile.c:~1218-1220 (`/* no-op (simplified) */`).
- Repro: `while true do break end` — expected: terminates; actual: hangs.
- Fix: maintain a loop-context stack in the compiler; `break` emits a JMP
  patched to the innermost loop's end (works for while/for/repeat).

### 5. Dotted/indexed/multi assignment statements silently discard the store
- Where: src/lcompile.c:~1340-1398 (generic statement path).
- Bugs:
  - `name.field = expr`: RHS is evaluated, then `(void)fld;(void)v;` —
    no table load, no OP_SETTAB.
  - `name.field` read (no `=`): code still advances '.' and the field as
    if they were `.`/`=`, then `parse_expr` parses — and discards — the
    *next* statement's first expression.
  - `name[expr] = v`: not assign/dot/call, so it is parsed as a bare
    read; the `= v` is then consumed as garbage statements. Lost.
  - `a, b = 1, 2`: only `b = 2` survives as a separate statement; `a`
    is never assigned.
  - Dotted call statement `io.write("x")`: takes the is_dot path, eats
    `(` as if it were `=`, never emits OP_CALL (expression context
    `local v = io.write("x")` works via a different path).
  - Bare global suffix statement `t[1]()` with global `t`: the
    "bare global reference" branch advances past `t` only — never calls.
- Repros:
  ```pfk
  local t = {}  t.x = 5  print(t.x)        -- expected 5; actual nil
  local t = {}  t[1] = 5 print(t[1])       -- expected 5; actual nil
  local a, b = 0, 0  a, b = 1, 2 print(a,b)-- expected 1 2; actual 0 2
  local y = 0  local t = {x=1}  t.x  y = 5 print(y)  -- expected 5; actual 0
  ```
- Fix: parse the LHS as a full place expression (table reg + key reg),
  then emit OP_SETTAB on `=`, OP_CALL on `(`, support a comma-separated
  LHS/RHS list with multi-value adjustment (see #8).

### 6. Functions: body compiled inline, params unbound, closure = whole chunk
- Where: src/lcompile.c:~536-552 (anonymous `function` in parse_primary),
  ~1312-1338 (`function name()` statement), ~797-817 (`parse_fn`).
- Bugs:
  - Parameter names are consumed and thrown away (no `declare_local`);
    body references to params resolve to globals or same-named outer
    locals.
  - The body is `parse_block`-compiled *in place* and executes where
    defined; a `return` in the body returns from the whole chunk.
  - `OP_CLOSURE reg,0,0` selects proto[sBx=0]; the compiler only ever
    builds one Proto (the chunk, compile_push), so calling the function
    re-runs the chunk from the top. Recursion therefore cannot work.
  - `fn`/`function name` always store with OP_SETG (global); there is no
    local-closure path. `local function f()...end` also lands here: the
    `local` parser sees no T_NAME after `local` (nvars=0) and the
    following `function` statement registers `f` globally.
  - Crash: `function t.f() end` — name logic assumes a single NAME;
    `.` token has `name==NULL`, passed to `strlen` in declare_local.
    Same for an anonymous statement `function(x)...end`.
- Repro:
  ```pfk
  local n = 100
  function f(n) print(n) return n + 1 end
  print(f(1))     -- Lua: prints 101 only. Actual: body runs at definition
                  -- (prints global/outer n), call re-runs the chunk.
  ```
- Fix: create a sub-Proto per function; compile the body into it with
  params declared as locals 0..k-1; emit JMP-over-body in the enclosing
  proto; emit OP_CLOSURE with the new proto index; support dotted/local
  names; store local vs global per syntax.

### 7. `local` declares before evaluating RHS; missing RHS never nil-filled; 8-name cap
- Where: duplicated code src/lcompile.c:~971-1034 (parse_block) and
  ~758-795 (`parse_let`).
- Bugs:
  - All names are declared (push_scope + declare_local) *before* the RHS
    is parsed, so `local x = x + 1` in a nested scope reads the new,
    uninitialized slot instead of the outer `x`.
  - `local a, b = 1`: loop breaks when the comma is absent; `b` gets no
    OP_NIL. Its slot deterministically holds a recycled temp's leftover.
  - Multi-value RHS (`local a,b = f()`): `parse_call` caps results at 1
    (`emit_nres = nres>0 ? 1 : 0`), so `b` is never populated (see #8).
  - Name list hard-capped: `if (nvars >= 8) { advance(c); break; }` —
    the 9th name is consumed and dropped, the rest misparses.
  - Duplicate in one statement (`local x,x = 1,2`): `find_local` scans a
    scope forward, so the first `x` wins.
- Repros:
  ```pfk
  999
  local a, b = 1
  print(a, b)        -- expected 1 nil; actual 1 999 (b's slot = recycled temp)
  ```
  ```pfk
  local a1,a2,a3,a4,a5,a6,a7,a8,a9 = 1,2,3,4,5,6,7,8,9  -- a9 dropped/misparsed
  ```
- Fix: parse all RHS expressions into temps first, then declare names
  and move; nil-fill missing values; request `nres = nvars` from a final
  call expression; grow the names array (or error) instead of capping.

### 8. No multi-value expressions anywhere (`return`, calls, varargs)
- Where: `ExprResult` is a single `reg` (src/lcompile.c:~275); return
  handling ~1206-1217 emits one `MOVE 1,e.reg` + `OP_RETURN 1`;
  `parse_call` emits at most 1 result; `...` (T_DOTS) hits the
  unknown-primary path and becomes nil.
- Repro:
  ```pfk
  return 1, 2        -- chunk/caller receives only 1; `,2` becomes dead
                     -- statements after the RETURN
  local a, b = f()   -- b never receives f's 2nd result (see #7)
  ```
- Fix: represent explist results as (base reg, count), OP_CALL with the
  real nres (0 = open), OP_RETURN with count, table-adjust at assignment.

### 9. Numeric `for`: no initial test, negative step never terminates, generic for unsupported
- Where: src/lcompile.c:~1079-1145. Body is emitted unconditionally; the
  only exit test (after increment) is `ctrl > hi`. `T_IN` is never
  consumed here — `for k,v in pairs(t)` is misparsed as numeric.
- Repros:
  ```pfk
  for i = 5, 1 do print(i) end        -- expected nothing; actual prints 5
  for i = 3, 1, -1 do print(i) end    -- expected 3 2 1; actual descends forever
  local t = {a=1}
  for k, v in pairs(t) do print(k) end -- expected a; actual garbage
  ```
- Fix: emit a pre-test jumping to END (sign-aware: exit when
  `step>0 and ctrl>hi` or `step<0 and ctrl<hi`); implement generic-for
  via the iterator protocol or reject it with a compile error.

### 10. `match`: arms are unreachable, separators need `,,`, all bodies eager, ≤16 arms
- Where: src/lcompile.c:~896-960 (`parse_match`); statement-only dispatch
  in parse_block (~1150) discards the result; subject limited to
  `parse_match_atom` (~822-894).
- Bugs:
  - An unconditional `OP_JMP jmpend` is emitted *before* all arms and
    patched to the end — the arm code after it is dead; result stays nil.
  - Between arms the code does `match_op(COMMA); if (!match_op(COMMA))
    break;` — a single `,` separator ends the match after arm 1.
  - Each arm's pattern and body are emitted (and thus executed) before
    its equality test — every body runs unconditionally (once #1 fixed).
  - Exit jumps are collected in a fixed `jmpout[16]`; arms past 16 keep
    their placeholder sBx=0 jump (back to instruction 0).
  - `local y = match x {...}` cannot work: parse_primary has no T_MATCH
    case, so `match` becomes an unknown-primary nil.
- Repro:
  ```pfk
  local x = 2
  match x { 1 => print(1), 2 => print(2) }
  -- expected prints 2; actual prints nothing, x/result untouched
  ```
- Fix: emit tests first branching to per-arm body blocks placed after
  all tests; accept one optional comma; dynamic patch list; parse the
  subject as an expression (add a parse_primary case for T_MATCH).

### 11. Chained comparisons are truncated
- Where: src/lcompile.c:~368-387 (`parse_comparison` uses `if`, unlike
  every other precedence level which uses `while`).
- Repro: `local b = 3 < 2 == false print(b)` — expected Lua: true
  (`(3<2)==false`); actual: `b=false`, `==false` parsed as stray
  statements.
- Fix: change `if` to `while` (fresh result reg per iteration is already
  the pattern used).

### 12. Table constructor: `[k]=v` unsupported, name shortcut loses suffixes/calls
- Where: src/lcompile.c:~675-725 (`parse_table`).
- Bugs:
  - An element starting with a NAME is consumed manually: if the next
    token isn't `=`, only the bare variable is copied — suffixes/calls
    (`{t.x}`, `{f(1)}`) are left in the stream and become extra elements.
  - `[expr] = value` entries are not recognized; they parse as
    positional nil/expr elements and shift indices.
  - `;` separators (valid Lua) hit the unknown-primary path and insert a
    spurious nil element.
- Repros:
  ```pfk
  local t = {[1] = 10} print(t[1])   -- expected 10; actual nil
  local u = {x = 7} local v = {u.x} print(v[1])  -- expected 7; actual = u (table)
  local w = {1; 2} print(w[2], w[3]) -- expected 2 nil; actual nil 2
  ```
- Fix: use peek2 to detect `NAME '='` / `'[' expr ']' '='` before
  committing; otherwise parse the element with full `parse_expr`;
  accept `,` or `;` separators.

### 13. Suffix/call parsing only works on plain names
- Where: src/lcompile.c:~560-640 (`parse_primary` NAME branch), paren
  branch ~545-553.
- Bugs: after a call or a parenthesized/table/string atom, no further
  suffix loop runs. Method syntax (`:`) is never handled.
- Repros:
  ```pfk
  local t = {m = function() return 1 end}
  print(t:m())          -- colon call: never parsed as a call
  print(f()[1])         -- result of f() is not indexable here
  print((f)())          -- parenthesized callee is not callable here
  ```
- Fix: one unified suffix loop over any atom: repeated
  `.NAME` / `:NAME args` / `[expr]` / `(args)`.

## S1/S2 — register allocator and encoding overflows (no bounds checks anywhere)

### 14. Register numbers overflow their fields and corrupt operands
- Where: `fresh_reg` src/lcompile.c:~178-188 (no limit check);
  `declare_local`/local allocation (`c->nlocals++` in parse_block,
  parse_let, for, parse_fn paths) — slots are *never* reclaimed
  (`pop_scope` only zeroes `Scope.n`; `nlocals`/`freereg` never
  decrease). MAKE_ABC/MAKE_ABx (include/lcore.h:158-159) shift A/B/C/
  sBx in unmasked: reg ≥256 bleeds into the next field.
- Deterministic repros (generated):
  - 260 successive `local vN = N` statements, then `print(v259)`:
    locals are monotonic, `v255+` write into truncated A fields.
  - One statement: `local t = {0,0,...}` with ~130 entries — parse_table
    allocates value+key regs per element with no recycling inside the
    constructor; SETTAB key reg >255 corrupts its B (table) operand.
  - One long expression (`1+1+1+...` ×300): binary-op levels allocate a
    fresh reg per operator and never free temps within an expression.
  - ~65 `for i=1,1 do end` loops: each leaks 4 persistent slots
    (i, step, hi, tmp) forever.
- Fix: enforce reg ≤ 255 in fresh_reg/declare (compile error), and
  implement temp freeing (register stack) inside expressions, tables,
  and call argument lists; reclaim loop scratch slots at loop end.

### 15. Jump targets >16383 silently clamp to instruction 16383; consts >16383 wrap
- Where: `cg_patch_rel` src/lcompile.c:~80-86 clamps to 0x3FFF instead
  of erroring; `cg_const` (~99-114) has no cap, and LOADK/GETG sBx is
  14-bit (masked on decode), so const index 16384 aliases const 0.
  (`cg_emit_ifeq` ~90-95, 9-bit sC clamp, is currently dead code — no
  callers — but would need the same treatment if used.)
- Repro (generated): a chunk whose `if`/`while` body exceeds 16383
  instructions (e.g. ~9000 print statements) branches into the middle
  of the body instead of past it; 17000 distinct global-name
  assignments then `print(<last>)` loads the wrong constant.
- Fix: hard compile error on out-of-range target/index (or trampolines /
  LOADKX-style escape), never clamp.

### 16. OP_SETG const index lives in the 8-bit A field — globals break after ~255 constants
- Where: every `MAKE_ABC(OP_SETG, ci, 0, reg)` (e.g. src/lcompile.c
  ~1330, ~1390); OP_GETG by contrast uses 14-bit sBx. ci ≥ 256
  truncates in A and bleeds into B.
- Repro (generated): assign 260 distinct globals `g0=0 ... g259=259`,
  then `print(g259)` — the write went to a wrapped/wrong constant.
- Fix: use an ABx-form SETG (or a separate global-name table indexed
  within range), and error past the limit.

## S2 — scoping

### 17. Scope stack discipline is broken: locals leak, `for` pops the wrong scope
- Where: `push_scope`/`pop_scope` src/lcompile.c:~206-235; parse_block
  never pushes a scope for if/while/repeat/function bodies and has no
  bare-`do` case; each `local` statement pushes a scope that is popped
  *nowhere*; `for`'s single `pop_scope` assumes its scope is on top.
- Consequences:
  - A local declared in a while/if body stays visible after the block.
  - In a `for` body, the loop's `pop_scope` actually pops the body's
    last local scope, leaving the for-scope (loop variable) active.
- Repros:
  ```pfk
  local i = 0
  while i < 1 do local z = 9 i = i + 1 end
  print(z)             -- expected nil; actual 9
  ```
  ```pfk
  for i = 1, 1 do local q = 7 local r = 8 end
  print(i, q, r)       -- expected nil nil nil; actual 1 7 nil
  ```
- Fix: push a scope at every compound-block entry and pop at exit;
  `local` declares into the *current* scope (no push); bare `do...end`
  gets its own scope. (Register slots may stay monotonic per #14's
  design, but visibility must follow the scope stack.)

### 18. Cached `Scope*` used after RHS parsing — realloc UAF
- Where: local handling src/lcompile.c:~987 and ~1024 (`s->vars[i].reg`
  read after each `parse_expr` in the RHS loop); same pattern in
  parse_let ~775-790. RHS parsing can push scopes (a `function` body
  containing a `local`), and `push_scope` may `realloc(c->stack)`,
  freeing the array `s` points into.
- Repro (needs scope-cap boundary, e.g. 8 prior `local` statements):
  ```pfk
  local a1=1 local a2=2 local a3=3 local a4=4
  local a5=5 local a6=6 local a7=7 local a8=8
  local a, b = function() local q = 1 return q end, 2
  print(a, b)          -- reads freed Scope -> garbage reg / crash
  ```
- Fix: copy the declared regs into a plain `int[]` before parsing RHS,
  or re-derive `&c->stack[idx]` on every iteration.

### 19. Loop variable aliases the loop counter
- Where: src/lcompile.c:~1100-1115 (`reg_ctrl = reg_i_local`).
- Repro:
  ```pfk
  for i = 1, 3 do i = 99 print(i) end
  -- Lua numeric-for: prints 1 2 3 (body writes to the loop var copy).
  -- Actual: prints 99 once; the increment then exits the loop.
  ```
- Fix: separate internal counter from the visible loop variable
  (copy in/out per iteration), or document/test the divergence.

## S2 — statement/expression parsing odds and ends

### 20. Unexpected tokens silently become nil (no diagnostics anywhere)
- Where: src/lcompile.c:~638-644 (unknown-primary: advance + OP_NIL),
  plus every ignored `match()` result (e.g. missing `then`/`do` in
  if/while — `accept_colon_or_then/do` return values are discarded).
  The leftover-`end` consumption in #2 and the corruption in #5 are
  partly *masked* by this.
- Repro:
  ```pfk
  local x =        -- EOF: compiles, x = nil, no error
  local = 3        -- compiles, silently discards everything
  ```
- Fix: a `compile_error()` that aborts with lexer line (see #23);
  never consume terminators/EOF in the unknown-primary path.

### 21. Non-NAME after `.` crashes the compiler
- Where: src/lcompile.c:~583-590 (suffix: `strlen(fld.name)` unchecked),
  also `function t.f()` (#6) and `chan` parsing (~1190s,
  `strlen(fld.name)`). Number/keyword/operator tokens have
  `name == NULL` (lexer memsets the token).
- Repro: `local t = {} print(t.1)` — segfaults in compile_push.
- Fix: require `fld.kind == T_NAME`, else compile error.

### 22. `goroutine` sugar lacks the dotted-path handling `go` has
- Where: src/lcompile.c:~1155-1180 vs go path ~1235-1310.
- Repro: `goroutine worker.sub(1)` — loads `worker`, sees `.` instead
  of `(`, spawns it with 0 args, and leaves `.sub(1)` to be misparsed
  as statements.
- Fix: share one spawn-parser helper for `go` and `goroutine`.

## S2 — lexer (src/llex.c, include/llex.h)

### 23. Line counter is dead
- Where: include/llex.h:54-59 (`Lexer.line`), src/llex.c whole file —
  `line` is initialized to 1 in compile_push and never incremented
  (whitespace, comments, and strings all skip `\n` silently).
- Effect: any future diagnostic (see #20) reports line 1 forever.
- Fix: count `\n` in the whitespace skipper, comment skipper, and
  string scanner.

### 24. Unterminated string reads past the buffer; `\"` ends the string early
- Where: src/llex.c:~101-142. The end scan is
  `while (s[raw] && s[raw] != q) raw++;` — it doesn't account for
  backslash escapes, and on EOF it does `s += raw + 1`, stepping past
  the NUL terminator; the next lex() then reads out of bounds.
  Short strings also happily span newlines.
- Repros:
  ```pfk
  print("a\"b")     -- expected: a"b. Actual: string `a\`, then name b,
                    -- then a new unterminated string...
  print("abc        -- EOF inside string: next token read is OOB (ASan)
  ```
- Fix: single scan that skips `\"` (escape-aware), stops with an error
  at newline/EOF, and clamps `pos` to the source end.

### 25. Block comments `--[[ ]]` are treated as line comments
- Where: src/llex.c:~18-29 (skip loop only handles `--` to end-of-line).
- Repro:
  ```pfk
  --[[
  print(1)        -- expected: commented out
  ]]
  print(2)        -- actual: prints 1 and 2
  ```
- Fix: recognize `--[[` (and Lua levelled `--[==[`) and skip to the
  matching `]]`, counting lines (#23).

### 26. Unknown characters silently become a no-op `T_OP` with op=0
- Where: src/llex.c:~166-175 (switch default falls through with
  `t.op = 0`, kind T_OP). Applies to `& | ! ~ ? $ @ \` and stray
  non-ASCII bytes.
- Repro:
  ```pfk
  local b = !true print(b)   -- expected: ! is not an operator -> error
                             -- (or unary-not if dialect intends it);
                             -- actual: b = nil, `true` becomes a statement
  ```
  (`!=` is handled as NEQ; a lone `!` or `~` vanishes into the parser's
  unknown-primary path.)
- Fix: return a T_ERROR token / compile error for unrecognized chars.

### 27. Numbers are lexed by bare `strtod` — malformed forms split silently
- Where: src/llex.c:~38-45.
- Bugs: `1..2` lexes as `1.` + `.2` (concat lost); `1e` as `1` + name
  `e`; `1abc`, `0b101` as number + name. No malformed-number error.
- Repro:
  ```pfk
  local s = 1..2 print(s)   -- Lua: malformed number error (or "12" if
                            -- concat intended). Actual: s=1, .2 discarded.
  ```
- Fix: hand-scan Lua/pm numerals (digits, optional frac/exponent with
  required digits; reject trailing dot before `..`, reject letters
  immediately following).

### 28. Lexer API has no source end; token names leak per token
- Where: include/llex.h:52-72 (`Lexer{src,pos,line,L}` — no length/end;
  compile_push passes `len` but it is never stored, src/llex.c relies on
  NUL termination), src/llex.c:~52-70 (every name/keyword token
  `malloc`s `t.name`; the compiler copies/interns names but never frees
  tokens — the 2-token lookahead ring overwrites `buf[]` entries,
  losing the pointers).
- Repro (C API): `compile_push(L, buf, 3, "")` with a non-NUL-terminated
  3-byte slice reads past it; compiling many chunks in a REPL grows
  memory by one allocation per name token (keywords included, though
  `Token.name` for them is never used).
- Fix: store an `end` pointer and bound every scan by it; return names
  as borrowed (ptr,len) slices into the source, or free each token when
  consumed/overwritten in the lookahead ring.

## Notes / non-issues checked
- Register *aliasing* of live locals by temps is not present in the
  simple cases: locals bump `freereg`, and `recycle_temps`
  (src/lcompile.c:~728-738) resets temps to `nlocals+1` only at
  statement boundaries; call-arg placement (dest = fnreg+1+narg) is
  safe because allocation is monotonic within a statement. The real
  allocator failures are the overflows/leaks in #14-16 and the
  scope-stack bugs in #17-19, not fresh_reg aliasing a live local.
- `cg_emit_ifeq` (9-bit target clamp) has no callers; OP_IFEQ is
  unreachable from the compiler today.
- String interning dedups constants by pointer (`cg_const`), which is
  correct assuming intern_string returns canonical pointers; numeric
  NaN constants would always append (minor, unreachable from literals).

## Suggested fix order
1. #2/#3 (block terminators, if/else patch) and #1 (`and`/`or`) — they
   break almost every non-trivial program today.
2. #5/#6/#9 (assignments, function protos+params, for tests).
3. #4/#10/#11/#12/#13 (break, match, comparison chain, tables, suffixes).
4. #7/#8/#17 (multi-value, local RHS order, scope discipline).
5. #14-16 (register/const/jump bounds), #18 (UAF).
6. #20-28 (diagnostics, lexer robustness, line numbers).
