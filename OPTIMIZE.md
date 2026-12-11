# PFK Speed Optimizations (BRRR notes)

> Some items are done, some are ideas. Read
> `docs/ARCHITECTURE.md` for the settled design; this file is the scratchpad.

## Benchmark Baseline (O2 build on Termux phone)
```
loop           4000002000000    0.36s
fib25          75025            0.08s
table array    0                0.06s
table hash+concat  0          0.12s
concat len     1020             0.06s
math.floor calls 600k          0.05s
closure calls  500k             0.14s
global inc     500k             0.16s
```

## Hot Paths Identified

### VM Dispatch (lvm.c:pfk_exec_body)
- **Computed GOTO** (label-based dispatch): ~15-35% speedup typical for switch-based VM dispatch
- **Opcode reordering**: OP_MOVE, OP_LOADI, OP_ADD etc most frequent — place case labels early

### Table Operations (ltable.c)
- **Lock contention**: PFK_LOCK/UNLOCK guards every table op; remove when pool not active via `if (pfk_pool_active)` check cached once per function entry
- **Array growth**: use realloc + memset; consider calloc for zero-init pages

### String Interning (lstate.c:intern_string)
- **String hash computation**: FNV-1a loop over chars; cache length in intern_string call chain to avoid strlen

### Global Access (lvm.c OP_GETG/OP_SETG)
- **Linear search via k[sBx]**: intern_string + table_get each access; could cache string pointer to offset in gtable for very hot globals, but that's semantic complexity

### Call Overhead (do_call in lvm.c)
- **Arg staging malloc for >64 args**: use VLA or bump allocator style for small narg counts

## Optimization Targets Per File

### src/lvm.c
1. Replace `switch(op)` with computed goto if compiler supports it (`__GNUC__ || __clang__`)
2. Cache `L->thread.stack` ptr as local alias in big loops, avoid repeated stack[base+a] lookups where possible
3. Inline `isfalse()` macro expanded at call sites in OP_NOT, OP_IF, OP_IFEQ? Keep as static inline.

### src/lstate.c / lcore.h inline helpers
1. Make all small helpers `__attribute__((hot)) static inline` to force inlining across translation units if compilation unit permits; or move to header with extern inline definitions under `__GNUC__`/`__clang__`

### src/ltable.c - table_get/table_set
1. Remove lock/unlock overhead when pfk_pool_active == 0 by testing once per function: `if (!pfk_pool_active) { /* fast path */ }` vs using PFK_LOCK which already has this check but adds branch mispredict penalty even when idle

## Implementation Order (test-driven)

Baseline: `make test`, then time `./pfk tests/bench.pfk` (moved out of tmp/) a few
times and take the median.

| # | Task | Status |
|---|------|--------|
| 1 | Per-opcode cases without nested switch; `x^2` inlined; integer-only concat fast path; direct nil/false checks in NOT/IF | done (lvm.c) |
| 2 | Constant folding of literal arithmetic at compile time | done (lcompile.c; tests/kfold.pfk) |
| 3 | Computed-goto dispatch | open (try under GCC/Clang, fall back to ordered switch) |
| 4 | Cache `L->thread.stack` alias in hot loops; keep small helpers static inline in lcore.h | open |
| 5 | Fast-path table ops when pool inactive (`pfk_pool_active` checked once per call) | open | → time it twice, take median
2. Apply computed goto dispatch → retest ✓→ speed up ~15% if GCC/Clang support it else fall back to switch but reorder opcodes by frequency from compiler analysis or runtime profiling later