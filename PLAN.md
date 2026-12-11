# Plan: Reorganize src/ into logical subdirectories for better maintainability

**Created:** 2026-12-11T13:08:06.577Z
**Agent:** Orchestrator

## Steps

1. [ ] Create src/core/, src/compiler/, src/lib/, src/net/, src/export/ directories
2. [ ] Move core files: lapi.c, lvm.c, lmathlib.c, ldebuglib.c -> src/core/
3. [ ] Move compiler files: lcompile.c, lstate.c -> src/compiler/
4. [ ] Move lib files: lbaselib.c, lbiolib.c, loslib.c, lstrlib.c -> src/lib/
5. [ ] Move net files: lbionet.c, lweb.c -> src/net/
6. [ ] Move export files: ldump.c, lai.c -> src/export/
7. [ ] Keep in root: lmain.c, lcorolib.c, lcoro2.c
8. [x] ✅ Update Makefile to include path changes
9. [x] ✅ Verify compilation with verify_project
10. [x] ✅ Run tests to ensure nothing broken
11. [x] ✅ Commit and push

## Notes

