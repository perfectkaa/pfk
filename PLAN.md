# Plan: Add more builtins and syntax to PFK, test, then commit and push to GitHub.

**Created:** 2026-12-11T05:03:36.469Z
**Agent:** Orchestrator

## Steps

1. [ ] Baseline build/test and git status
2. [ ] Add string/table/base/math/os/utf8 builtins in src/*lib*.c following existing stack convention (copy args by value before top=0, results in stack[0..], top=result count)
3. [ ] Add syntax sugar: fn(a)=>expr lambda, := local alias, elif alias, keeping Lua core intact
4. [ ] Add tests/test_newbuiltins.pfk and tests/test_syntax2.pfk
5. [ ] Build and run full test suite, fix regressions
6. [ ] Update README/docs/PROGRESS
7. [ ] Commit and push to GitHub (gh_whoami, push or create repo)

## Notes

