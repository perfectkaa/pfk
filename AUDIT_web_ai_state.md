> **Status:** point-in-time audit snapshot — most findings have since been
> fixed. Read as history of the audit, not as the current code state.

# Audit: lweb / lai / lstate / ltable / lapi / lcoro2 / lcorolib / lmain

Read-only audit by agent_f6b91a62. **No source files were changed.** Line numbers are approximate (±3 lines).
Severity: **C** = memory corruption, crash or hang · **H** = wrong results or data loss · **M** = leak, race or robustness problem.

## Tables and key canonicalisation (lstate.c table_set/table_get, ltable.c, lapi.c)

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| T1 | H | lstate.c ~136 (`table_set`), ~99 (`table_get`), ltable.c ~59/95, lapi `lua_geti/seti` | Number keys are truncated with `(int)key->u.n`, so a non-integer float key is stored in the array part. `t[1.5]` writes the same slot as `t[1]`. | `t={} t[1]="a" t[1.5]="b" print(t[1])` prints `b` | Use the array part only when `d == (double)(int)d && d >= 1 && d <= INT_MAX`. Hash any other value by its bits. |
| T2 | H | same paths | NaN keys are accepted. `(int)NaN` is undefined behaviour, and `values_equal` is false for NaN, so every `t[0/0]=v` adds a slot that can never be read back or overwritten. This fills the hash and forces it to grow. | `for i=1,100 do t[0/0]=i end` keeps growing the table | Raise "table index is NaN" in `table_set`. Return nil from `table_get`. |
| T3 | C | lstate.c ~139 `while (ns < n) ns *= 2;` (same loop in ltable.c `grow_array` ~11 and lapi.c `lua_seti`) | With large n, `ns` overflows int (undefined behaviour; it wraps to INT_MIN and then 0), so the loop never ends. Smaller large values call `realloc` for gigabytes, and the result is not checked for NULL. | `t={} t[1500000000]=1` hangs at 100% CPU. `t[1e9]=1` tries to allocate 16 GB, then dereferences NULL. | Add a sparse limit: if `n > 2*nasize + 64`, store the key in the hash part. Check `realloc` for NULL. |
| T4 | H | lstate.c `table_len` ~232, lapi.c `lua_rawlen`/`lua_len` | `#t` returns `nasize`, which is the array **capacity** (a power of two), not the border. | `t={} t[1]=1 t[2]=2 t[3]=3 print(#t)` prints 4 | Binary-search for the last non-nil slot in `array[0..nasize)`. |
| T5 | C | ltable.c `lua_next` ~205-245 | When the previous key is a string, it records the probe **offset** `i`, not the slot index `idx`, and then restarts at that slot instead of the next one. It returns the same key again (infinite `pairs` loop) or skips keys. A hash key that is a number ≤ 0 (for example `t[0]`, `t[-1]`) sets `arr=0`, so iteration restarts at the beginning, again looping forever. Boolean, table or pointer keys `return 0`, which ends iteration early. Results are written to `top+1` and `top+2` without growing the stack. | `t={a=1} k=next(t) print(next(t,k))` returns `a` again. `t={[0]=1}` loops forever under `pairs`. | Find the key's actual slot `idx` with `values_equal`, then continue from `idx+1`. Grow the stack before writing. |
| T6 | H | ltable.c `lua_rawset` ~117 | If the probe finds no free slot, the loop just ends. The key is silently dropped (the hash never grows). `lua_rawsetp` has the same problem. | Create a table with `lua_newtable` (4 hash slots), then `lua_rawset` 5 string keys. The 5th is lost. | Delegate to `table_set`, which knows how to grow the hash. |
| T7 | M | ltable.c (all `lua_raw*`), lapi.c `lua_geti/seti/rawlen` | These functions read and write `t->array` and `t->hash` **without** `pfk_shared_state_lock`. Meanwhile `table_set` on a worker thread can `realloc` or free those same buffers, causing use-after-free. | `go` worker calls `table_set` on `_G` while the main thread calls `lua_rawgeti` on the same table | Route all access through `table_get`/`table_set`, or take the lock. |
| T8 | M | lstate.c `values_equal` ~74 | `LUA_TTHREAD` and `LUA_TUSERDATA` keys always compare unequal, so `t[co]=x` can never be found and each assignment adds a duplicate slot. | Use a thread value as a key twice | Compare `u.ptr` for these tags. |

## C API stack (lapi.c, ltable.c, lstate.c index2adr)

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| A1 | C | lstate.c `index2adr` ~308 vs. all `lua_push*` in lapi.c | The code uses two incompatible stack layouts. Every push does `top++` and then writes `stack[top]`, so the top value is at `stack[top]`. But `index2adr(-1)` returns `stack[top-1]`, and `index2adr(1)` returns `stack[0]`. `lua_rawset` and `lua_settable` read the value at `top-1` and the key at `top-2`, and they pop only **one** slot. | `lua_pushstring(L,"x"); lua_tostring(L,-1)` does not return `"x"`. `push k; push v; lua_settable(L,t)` stores the wrong pair and leaves the key on the stack. | Choose the `[0..top)` layout (which the C built-ins already use): write `stack[top]`, then `top++`. Make `settable` and `rawset` pop 2. |
| A2 | C | lapi.c `lua_concat` ~384 | `snprintf(tmp,16,"%.14g")` returns the untruncated length (up to 24), and `memcpy(buf+pos,tmp,l)` copies that many bytes. This reads past the end of `tmp` and writes past `buf`, which only reserved 16 bytes per number. | Push `-1.2345678901234e-100` and call `lua_concat(L,1)` | Use `char tmp[32]`, a budget of 32 bytes per number, and `l = min(l, sizeof tmp - 1)`. |
| A3 | H | lapi.c `lua_ref` ~404 | It uses `registry->array[1]` as a counter, but `luaL_newstate` stores `_G` there. It reads pointer bits as a double, then overwrites the `_G` registry slot. | Call `lua_ref(L,0)` after `luaL_newstate` and get a garbage reference | Use a dedicated free-list slot or field. |
| A4 | M | lapi.c `lua_settop` (negative n), `lua_touserdata`, `lua_setmetatable` | No bounds or tag checks. `lua_settop(L,-100)` makes `top` negative. `setmetatable` with a non-table value stores a garbage `u.tab`. | — | Clamp `top` and check tags. |

## lai.c (tensors)

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| I1 | C | `tensor_new` ~55, `ai_relu`/`ai_sigmoid` ~113-124 | With negative dimensions, `tensor_new` allocates 1×1 but stores the raw `rows`/`cols`. `relu` and `sigmoid` then loop over `rows*cols` elements, which is positive when both are negative, causing a heap overflow. | `t=ai.tensor(-3,-4) ai.relu(t)` writes 12 doubles into an 8-byte buffer | Reject dimensions ≤ 0 (return nil), or store the clamped values. |
| I2 | C | `ai_set`/`ai_get` ~83/89, `matmul`, `softmax` | `r*t->cols+c` is computed as an int and overflows for tensors with more than 2^31 elements. The `calloc` result is never checked for NULL. | `t=ai.tensor(50000,50000) ai.set(t,49999,49999,1)` writes through a NULL pointer or a negative index | Use `size_t` index math, check `calloc`, and reject when `r*c > SIZE_MAX/8`. |
| I3 | C | `ai_cross_entropy` ~157 | The guard `(r*cols+c) < n` is always true, and the shape of `y` is never checked, so it reads `y->data` out of bounds. The label logic is also wrong: it compares a one-hot value to the column index. | `ai.cross_entropy(ai.tensor(2,3), ai.tensor(1,1))` reads out of bounds. With logits `[0,0]` and y `[1,0]`, it returns loss 0 (should be ln 2). | Require `y->rows == logits->rows`. Use either one class index per row (`y` is rows×1) or one-hot (`y[r][c]==1`), and check the matching bound. |
| I4 | C | every `ai_*` | Arguments are used without checking their type or for NULL (`L->thread.stack[0].u.ptr`). Freed tensors stay usable (use-after-free, double free). | `ai.get(nil,0,0)` segfaults. `ai.free(t) ai.free(t)` is a double free. | Check `tag == LUA_TLIGHTUSERDATA && ptr`. Add a magic or handle table to catch use after free. |

## lweb.c

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| W1 | C | `web_route` ~133 | `r = &routes[nroutes]` is taken **before** the limit check, so the 33rd route writes to `routes[32]`, past the array and the struct (heap overflow). | Call `web.route` 33 times after `web.listen` | `if (g_server->nroutes >= 32) return 0;` first. |
| W2 | C | `web_serve` ~195-202 vs. `web_stop` ~113 | `web_stop` (from another goroutine) frees `s` and sets `g_server=NULL`. `accept` then fails, and `web_serve` reads `g_server->running`, causing a NULL dereference or use-after-free. `running` is a plain int (data race). | `go(function() coro.sleep(100) web.stop(srv) end) web.serve()` | Copy `s` locally in `serve`. Make `running` atomic. Have `stop` call `shutdown(fd)` only, and let `serve` do the `close`/`free` after the loop. |
| W3 | M | `web_serve` ~196 | `accept` failing with EMFILE/ENFILE (or any persistent error) hits `continue`, which busy-spins at 100% CPU. This contradicts the "heat-safe" claim. | Exhaust fds (`ulimit -n 20`) and connect many clients | On errors other than EINTR/ECONNABORTED, back off (`usleep`) or break. |
| W4 | C | `handle_request` ~178 | `send` on a socket the peer has already closed raises SIGPIPE, which kills the whole interpreter. Partial sends are not retried. | `printf 'GET / HTTP/1.0\r\n\r\n' \| nc -q0 host port` (client closes immediately) | `send(..., MSG_NOSIGNAL)` (or ignore SIGPIPE) and loop until all bytes are sent. |
| W5 | H | `handle_request` ~163 | A single `recv` call: the request line may be split across reads (partial read), and the headers and body are never parsed. `route_lookup` is never called, so **registered routes are never invoked**. | `web.route("GET","/x",f)`, then a request for `/x` still gets the echo | Read until `\r\n\r\n` with a size cap, then dispatch through `route_lookup`. |
| W6 | M | `web_listen` ~91-110 | The `socket()` return value is not checked. Calling `listen` a second time overwrites `g_server`, leaking the previous fd and struct. The port is not type-checked. No `SOCK_CLOEXEC`. | Call `web.listen(8080)` twice and the first fd leaks | Check for `fd < 0`. Stop or refuse an existing server. Use `SOCK_CLOEXEC`. |
| W7 | M | `web_stop` ~118 | `if (g_server == s)` is evaluated after `free(s)` (pointer use after free). There is no tag or NULL check on the argument. | — | Compare first, then free. |

## lcoro2.c / lcorolib.c

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| G1 | H | lcoro2.c `chan_send` ~193 | When the 64-slot ring is full, the value is **silently dropped** (no blocking, no error). | Send 65 values without receiving: only 64 arrive | Wait on a "not full" condition variable, or return false. |
| G2 | M | lcoro2.c `box_chan` ~92 | Scans `box->hash` without the shared lock. A concurrent `table_set` on the box (rehash plus `free`) causes a use-after-free. | — | Cache the `Chan*` in a pointer key read under the lock. |
| G3 | M | lcoro2.c barrier, chan | No tag or NULL checks (`barrier_hit(nil)` segfaults). The barrier is one-shot (`done` is never reset). There is no `chan.free` or `destroy`, so the mutex and memory leak. | — | Validate arguments and add a free function. |
| G4 | M | lcoro2.c `global_go` ~258 | `nargs = top-1` can be -1 when `top==0` and `stack[0]` holds a stale function. | — | `if (top < 1) return 0;` |
| G5 | M | lcorolib.c `co_create` ~56 | Each `coroutine.create` builds a whole new `luaL_newstate` that is never freed. Closing it would also call the global `pfk_go_shutdown()` and kill every goroutine. `resume`, `yield` and `wrap` are stubs (they never run `f`). `status` reports "suspended" for any light userdata (for example a tensor). | Call `coroutine.create(f)` in a loop and memory grows without bound | Implement real coroutines, or make `create` raise "not implemented". |

## lmain.c / pfk_dofile

| # | Sev | Location | Bug | Repro | Fix |
|---|---|---|---|---|---|
| M1 | C | lmain.c `run_script` ~181, lapi.c `pfk_dofile` ~455 | `ftell` returns -1 for pipes and FIFOs, so `malloc((size_t)-1+1)` is `malloc(0)`, followed by `fread(src,1,SIZE_MAX,f)`: a heap overflow. | `pfk <(echo 'print(1)')` | If `sz < 0`, read in chunks with a growing buffer. Always check `fseek` and `ftell`. |
| M2 | C | lmain.c `-` branch ~238 | The buffer has 1 MiB, `fread` can return the full 1 MiB, and then `buf[got]=0` writes 1 byte past the end. Larger input is also silently truncated. | `head -c 1048576 /dev/zero \| pfk -` | `malloc(N+1)`, or read dynamically until EOF. |
| M3 | H | lmain.c `dostring` ~64 | The `lua_pcall` result is ignored, so runtime errors are never reported and the exit code is 0. | `pfk -e 'error("x")'; echo $?` prints 0 | Propagate a non-zero status and print the error message. |
| M4 | M | lmain.c `load_stdlibs` ~41 | `luaL_newstate` already opens base..debug, so they are opened twice (duplicate closures leaked, globals overwritten). | — | Open only coro2, web and ai here. |
| M5 | M | lmain.c `repl` ~117 | `getline` is passed an uninitialised `size_t len`. If `realloc` fails, the old `line` leaks. A real syntax error containing "expected" (e.g. `'=' expected`) puts the REPL in continuation mode forever. | Type `x y` at the prompt and it stays on `...` | Set `len=0`. Use a dedicated "incomplete" marker from the compiler (for example `<eof>`). |
| M6 | M | lmain.c `print_results` ~87 | `d == (lua_Integer)d` with an int cast is undefined behaviour for \|d\| > 2^31. | `print_results` on 1e10 | Range-check before the cast, or use `%.14g`. |

## Highest priority
T3 (hang or OOM on a large index), T5 (infinite `pairs` loop), A1 (inconsistent stack layout in the whole C API), A2, I1, I3, W1, W2, W4, M1, M2.
