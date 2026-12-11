> **Status:** point-in-time audit snapshot — most findings have since been
> fixed. Read as history of the audit, not as the current code state.

# Stdlib audit (read-only: no src/ files changed)

This is a static audit. I did not run the repros. Line numbers marked `~` are approximate, so use the function names to find the code.
Severity: **C** = memory corruption or crash, **B** = wrong result or out-of-bounds read, **F** = functional bug.

## lstrlib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 1 | s_rep L131-141 | C | `int total = slen*cnt` overflows. The `malloc` result is not checked, so the copy loop writes past the buffer or through NULL. | `string.rep("abc", 1431655766)` (total wraps to 2) or `string.rep("ab", 2^30)` | Compute the size as `size_t` and check `cnt > (MAXSTR)/slen`. Check `malloc`. Return an error string or nil. |
| 2 | s_find ~L205-213 | C | `p` is `stack+1`. `setnvalue(stack+1, …)` overwrites it, then `setstrvalue(stack+2, p->u.s)` reads the double's bits as a `T_String*`. That is a wild pointer. | `print(string.find("hello","ll"))` | Save `T_String *ps = p->u.s` before writing results. Lua also returns only 2 values here, so drop the third. |
| 3 | s_gsub ~L290-310 | C | `buf = malloc(hl+1)`, but the replacement can be longer than the needle, so this is a heap overflow. An empty pattern (`nl==0`) makes `i += -1`, which loops forever while writing. | `string.gsub("aaaa","a","bbbbbbbb")` ; `string.gsub("abc","","x")` | Use a growable buffer or precompute the size as `hl + found*(rl-nl)`. Reject or handle `nl==0`. Also copy the tail `hay[i..hl)`: `gsub("abc","zz","")` currently returns "ab". |
| 4 | s_byte L98-103 | C | Writes `n = len` results into `stack(L)+i` without growing the stack, so a long string overflows the stack. It also ignores `i` and `j`. | `string.byte(string.rep("a",100000))` | Honour `i` and `j` (default `i..i`) and grow the stack before writing. |
| 5 | s_format ~L225-270 | C | Space is only checked at the loop head (`dst-buf<511`), and one step can emit 2 bytes (default case) or up to 11 (`%d`). That overflows `buf[512]` on the stack. | `string.format(string.rep("a",510).."%q")` | Check remaining space before every write and use `snprintf(dst, buf+512-dst, …)`. |
| 6 | s_format | F | `top(L)=0` runs before the loop, so `argi <= top(L)` is always false and every argument comes out as 0 or "". If that is fixed, `stack+argi-1` points at `fmt` itself, which is off by one. `%d` also does `(int)` on non-numbers. | `string.format("%d", 5)` gives "0" | Save `nargs=top(L)` first and read `stack[argi]` with argi starting at 1, plus type checks. |
| 7 | s_sub L72-79 | F | A negative `i` or `j` is not counted from the end. `sub("hello",-3)` returns the whole string. | `string.sub("hello",-3)` | Lua rule: `if (i<0) i = max(slen+i+1,1)`, same for `j`. |
| 8 | s_lower/s_upper | F | Results are silently cut to 511 bytes (`buf[512]`). | `#string.upper(string.rep("a",600))` gives 511 | Use a heap buffer of length `len`. |
| 9 | all s_* | B | Argument count is never checked. `stack[1]` and `stack[2]` are read past `top`, so stale values from earlier calls get used. | `string.rep("x")` after another call | Check `top(L)` against the required arity before reading. |

## lbaselib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 10 | l_tostring ~L141 | C | `memcpy(buf[64], s, len)` with no length check, so any string of 64+ bytes overflows the stack. | `tostring(string.rep("a",100))` | If the argument is already a string, return `p->u.s` directly. |
| 11 | l_unpack ~L300 | C | `t` points at `stack[0]`. `*res(L,0) = array[0]` overwrites that slot, so on the next pass `t->u.tab` reads a number as a pointer. `res()` can also `realloc` the stack, which leaves `t` dangling. | `unpack({1,2,3})` | Copy `T_Table *tb = t->u.tab` first. Use the real length (`table_len`), not `nasize`. |
| 12 | res() ~L86 | C | `realloc` result is not checked. It also invalidates any `TValue*` a caller is still holding. | huge `unpack` | Check for NULL and re-fetch pointers after growth. |
| 13 | l_load ~L410 | B | `intern_string("load not implemented", 22)`, but the literal is 20 bytes, so this reads past the end. `l_loadstring` passes 25 for a 26-byte literal, which truncates it. | `print(load("x"))` | Use `strlen` or `sizeof(lit)-1`. |
| 14 | l_assert ~L258 | F | `res(0)=nil` overwrites `p` before `p->tag` is checked, so the custom message is always lost. It also never raises an error. | `assert(false,"m")` | Read the message before writing results, and raise a real error. |
| 15 | l_tonumber | F | `strtod` endptr is not checked, so `tonumber("abc")` returns 0 instead of nil. The base argument is ignored. | `print(tonumber("abc"))` | Check that `end != data` and that only trailing spaces follow; otherwise return nil. |
| 16 | l_select | F | A negative index is clamped to 1 instead of counting from the end. | `select(-1,1,2,3)` | `if (k<0) k = n+k`; error if the result is <1. |

## ltablib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 17 | t_insert ~L70 | C | After `grow_array` sets `nasize=ns`, the shift loop starts at `i = tb->nasize` and writes `array[nasize]`. That is one TValue out of bounds on every insert. | `t={} table.insert(t,"x")` | Track the logical length separately from capacity and shift with `i = len` down to `p`. |
| 18 | t_insert | C/F | The 2-arg form `insert(t,v)` reads `val` from `stack+2`, which is stale. A numeric `v` is treated as a position. A huge position makes `grow_array` call `realloc` for gigabytes, with no NULL check. | `table.insert(t,5)` ; `table.insert(t,1e9,1)` | Branch on `top(L)==2` or `==3`, bound-check `pos` against `len+1`, and check `realloc`. |
| 19 | t_concat ~L135 | C | Each non-string gets a 16-byte budget, but `snprintf` returns the untruncated length (up to 21 or more). `memcpy(..., n)` then reads past `tmp[16]` and writes past `buf`. | `table.concat({-1.2345678901234e-300})` | Use `tmp[32]` and `n = min(n, sizeof tmp-1)`, or two passes with real lengths. |
| 20 | t_concat/t_remove/t_sort | F | They use `nasize` (capacity) as the length, so trailing nils show up as "nil". `concat` ignores `i` and `j`. `sort` ignores the comparator, and its mixed-type comparator returns 0, so the order is inconsistent. | `table.concat({1,2})` after grow | Use `table_len`. Raise an error on non-string/number values like Lua does. |

## lmathlib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 21 | m_atan2/mod/pow/fmod/max/min/randomseed | B | No arity or type check. They read `u.n` of stale or non-number slots, e.g. string pointer bits as a double. `math.atan(x)` is mapped to atan2 and reads a stale `x`. | `math.atan(1)` ; `math.max()` | Add a `checknumber` helper and give `atan` a default `x=1`. |
| 22 | m_random | F | `(int)` of NaN or a huge value is undefined behaviour. `random(m,n)` is ignored, and the result is 0..n-1 instead of 1..n. | `math.random(6)` can return 0 | Use `1 + rand()%n`, support `(m,n)`, and range-check. |

## loslib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 23 | o_remove ~L119 | B | `intern_string(r==0 ? "" : "error", 5)` reads 5 bytes from the 1-byte `""`. | `os.remove(existing_file)` | Use `strlen`. On success return `true` only. |
| 24 | o_date ~L80 | B | When `strftime` returns 0 (result >255 bytes), `buf` is indeterminate and `strlen(buf)` reads past it. | `os.date(string.rep("%c",50))` | `size_t n = strftime(...); intern(buf, n)`. |
| 25 | o_rename | F | On success it returns 1 while `top=0`. With non-string args it returns the argument itself. | `os.rename(1,2)` | Set results explicitly. |
| 26 | o_tmpname | F | Fixed name `/tmp/lua_<pid>`, so it is predictable and collides between calls. | — | Use `mkstemp`. |

## lbiolib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 27 | i_close/i_read | C | A raw `FILE*` lightuserdata is not invalidated after `fclose`, so double close or read-after-close is a use-after-free. `io.close(io.output())` closes stdout. | `f=io.open("x") io.close(f) io.close(f)` | Wrap it in a box `{FILE*fp}` and set `fp=NULL` on close. Refuse to close std streams. |
| 28 | i_write ~L95 | F | `top(L)=0` before the loop, so it never writes anything. Its index also starts at the file argument. | `io.write(io.output(),"hi")` prints nothing | Save `n=top(L)` first and loop over `i=1..n-1`. |
| 29 | i_open | F | Mode is ignored and the file is always opened `"r"`. | `io.open("o","w")` | Pass the validated mode. ✅ fixed — arg count captured before `top(L)=0`; `io.open(p,"w")` now writes. |

## lutf8lib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 30 | u_len | F | On an invalid byte it `break`s and returns a partial count. Truncated sequences are counted as valid. | `utf8.len("a\x80b")` gives 1 | Return `nil, pos`. Check `i+adv<=len` and the continuation bytes. |
| 31 | u_offset | F | Returns the byte after the n-th character instead of its start, so it is off by one for multibyte text. n<=0 is unsupported. | `utf8.offset("éa",1)` gives 2 (should be 1) | Return the position before advancing. |
| 32 | u_codepoint | F | Ignores `pos`. Treats continuation bytes 0x80-0xBF as lead bytes. | `utf8.codepoint("\x80\x80")` | Validate the lead byte. |

## ldebuglib.c
| # | Loc | Sev | Bug | Repro | Fix |
|---|-----|-----|-----|-------|-----|
| 33 | d_traceback ~L49 | B | `intern_string("stack traceback:", 18)`, but the literal is 16 bytes, so this reads 2 bytes past the end. | `print(debug.traceback())` | Use `16` or `strlen`. |
| 34 | d_getinfo | B | `malloc` results are not checked, and the table is leaked on every call. | loop `debug.getinfo()` | Use the shared table constructor and check allocations. |

## Cross-cutting
- No C function checks `top(L)` (arity) before reading `stack[k]`. Add `checkarg(L,i,type)` helpers that raise a Lua error instead.
- Many functions set `top(L)=0` and then `return 1` without `top=1` (s_len, s_byte non-string branch, o_time, o_clock, …). Make the return count and `top` agree.
- Unchecked `malloc`/`realloc` throughout, including `set_cfunc_*` and `get_subtable`.
- Raise an error where Lua does, instead of returning `""`, `0` or `nil`.

Top priorities: #2, #10, #11, #17, #1, #3, #19, #5, #27.
