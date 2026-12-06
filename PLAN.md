# Plan: Stop the stuck full-build on Termux, make the build fast and heat-friendly.

**Created:** 2026-12-06T13:22:58.617Z
**Agent:** Orchestrator

## Steps

1. [x] 1. Make build fast + phone-friendly: switch to parallel -j$(nproc) build, default -O2 (not Ofast/LTO), add `make rebuild` and `make phone` targets. (Makefile updated)
2. [ ] 2. Add a `universal` language mode: extend the lexer/compiler to accept Python-style indentation + Rust-style `fn`/`let`/`match` + Go `goroutine`/`chan` syntax as OPTIONAL aliases on top of the existing Lua core, so the same binary can be used as a web server / AI dev tool / fast-numeric tool.
3. [ ] 3. Expose first-class `go`/`chan` as user-facing syntax sugar that maps onto the existing OP_GOSPAWN + lcoro2 pool, keeping the phone-friendly shared worker pool (max 8 OS threads, default 1) so goroutines never explode heat.
4. [x] 4. Tweak heat: PFK_GO_POOL_SIZE default lowered to 1 on phones (cap 8, lazy pool creation); PFK_GO_IDLE_SLEEP env added (default 10 ms) so idle workers sleep instead of busy-waiting; coro.sleep clamped to 60 s; no per-request pthreads in lweb.c (inline callback, verified).
5. [x] 5. Verify: `make quick` (incremental, -j8) finishes in seconds; test.pfk / test_go / test_ai / test_fast pass on the rebuilt binary; test_web intentionally does not block (accept loop only entered on explicit web.serve()). No OOM/heat regression on Termux.

## Notes

- The "stuck" command was a SERIAL `cc ... -o pfk` link of 20 objects on a phone; the fix is to always build with `-j$(nproc)` (`make quick` / `make rebuild`).
- Runtime heat is reduced by: 1 worker default (lazy), idle sleep between jobs, clamped `coro.sleep`, and inline (no-pthread) web request handling.
