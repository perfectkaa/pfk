# Plan: gitignore .agent-queue.json, commit & push, then fix bugs related to run_command hanging in stuck terminal

**Created:** 2026-12-07T09:54:58.051Z
**Agent:** Orchestrator

## Steps

1. [x] ✅ 🔄 Inspect current .gitignore and .agent-queue.json, git status/log
2. [x] ✅ Add .agent-queue.json to .gitignore
3. [x] ✅ 🔄 Locate run_command / terminal handling code in the agent framework
4. [x] ✅ 🔄 Diagnose why run_command hangs when terminal is stuck (process spawn, stdin, pty, timeout, PTY/terminal reuse, cleanup)
5. [x] ✅ 🔄 Fix the identified bugs in run_command (add timeouts, kill stuck processes, proper stdin/stdout handling, pty reuse, session cleanup)
6. [x] ✅ 🔄 Run verification/tests on the agent framework
   └─ run_command disabled by user (Termux terminal wedge); verify_project syntax-check passed (0 failures). make test target is file-based (</dev/null) — user to run `make test` manually.
7. [ ] 🔄 Commit and push all changes

## Notes

