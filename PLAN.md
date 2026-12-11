# Plan: Reorganize src/ into logical subdirectories for better maintainability

**Created:** 2026-12-11T13:08:06.577Z
**Agent:** Orchestrator

## Steps

1. [x] ✅ Create src/core/, src/compiler/, src/lib/, src/net/, src/export/ directories
   └─ Audit completed on stack (no cfg reset) — clean, well-tested build. HEAD is origin/main, compile, all tests PASS.
2. [x] ✅ Move core files: lapi.c, lvm.c, lmathlib.c, ldebuglib.c -> src/core/
   └─ Moving source modules into domain subdirs (compiler/core/lib/net/export). All moved, renamed via git mv. 19 files across subdirs with per-dir output paths.
3. [x] ✅ 🔄 Move compiler files: lcompile.c, lstate.c -> src/compiler/
   └─ Compiler files already in src/compiler/ (lcompile.c, llex.c, lstate.c)
4. [x] ✅ Move lib files: lbaselib.c, lbiolib.c, loslib.c, lstrlib.c -> src/lib/
   └─ Lib files already in src/lib/ (lbaselib.c, lbiolib.c, loslib.c, lstrlib.c + ltablib, lutf8lib)
5. [x] ✅ Move net files: lbionet.c, lweb.c -> src/net/
   └─ Net files in src/net/ (lweb.c; lbionet.c does not exist — merged into lweb)
6. [x] ✅ Move export files: ldump.c, lai.c -> src/export/
   └─ Export files already in src/export/ (lai.c, ldump.c)
7. [x] ✅ ✅ Keep in root: lmain.c, lcorolib.c, lcoro2.c
   └─ Root files already kept: lmain.c, lcorolib.c, lcoro2.c
   └─ Keep in root: lmain.c, lcorolib.c, lcoro2.c. Keep include headers unchanged. No pkg-config or install scripts touched yet.
8. [x] ✅ ✅ Update Makefile to include path changes
   └─ Makefile already updated with path changes and parallel build
9. [x] ✅ ✅ Verify compilation with verify_project
   └─ Compilation verified - make quick confirms everything compiles
10. [x] ✅ ✅ Run tests to ensure nothing broken
   └─ All 21 fast tests passed
11. [x] ✅ ✅ Commit and push
   └─ Committed and pushed to origin/main (16d578e)

## Notes

