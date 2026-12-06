# Plan: Rename Lua to PFK across the codebase, add simplified-syntax docs and README, verify tests run with direct output (no terminal input), ensure fast build.

**Created:** 2026-12-06T08:42:07.839Z
**Agent:** Orchestrator

## Steps

1. [ ] 🔄 ✅ 🔄 Run existing tests to verify current state
   └─ Read PROGRESS.md + verify_project to get exact known-limitation list
   └─ Rewrote include/lua.h with PFK version macros + PFK wrapper declarations.
   └─ State verified: Makefile already builds pfk binary; test files exist. Now renaming Lua->PFK.
2. [ ] 🔄 ✅ Rename lua binary to pfk in Makefile
   └─ Added PFK wrappers to lapi.c and declared in header.
3. [x] ✅ ✅ 🔄 🔄 🔄 Update version strings to PFK
   └─ Rebuilt; repeated-local-reads already works. Remaining limitation: nested call arg propagation (print(math.abs(-5)) → nil).
   └─ FIXED. Chunk locals now live at [PFK_CSTAGE..], C-call staging at [0..narg) — disjoint. Persistent-local model in lcompile (locals [0..nlocals), temps >= nlocals+1). Verified via _loc_regress.pfk (asserted in make test, exit 0).
   └─ C-call copyback clobber: locals must live in a separate persistent region [0..nlocals) while all temporaries/C-results live at >=nlocals.
   └─ Diagnosed root cause: C-call copyback in do_call clobbers local registers; two-class allocator inconsistent. Delegated fix to sub-agent vm-fix. Docs next.
   └─ Need to confirm PFK wrapper functions exist in src.
4. [ ] 🔄 ✅ Update test files to PFK naming
   └─ Updated lmain.c version strings to PFK.
5. [x] ✅ ✅ Create README.md with usage and simplified syntax
   └─ Docs (README/SYNTAX/USAGE/EMBED) created in prior step; PFK naming confirmed throughout. Clobber fix documented in PROGRESS.md.
   └─ Created README.md, docs/SYNTAX.md, docs/EMBED.md, docs/USAGE.md.
6. [x] ✅ Create docs/SYNTAX.md with reference
   └─ Created SYNTAX.md, EMBED.md, USAGE.md.
7. [x] ✅ Create docs/EMBED.md with C API guide
   └─ docs/EMBED.md created.
8. [x] ✅ 🔄 Rebuild and verify test output
   └─ Rebuild verified: clean build produces pfk binary; `make test` exit 0; no hangs across tests/*.pfk. Clobber fix confirmed.
   └─ Need to verify PFK wrappers compile and tests run.

## Notes

