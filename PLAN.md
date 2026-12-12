# Plan: Audit seluruh codebase PFK, lalu: (1) optimasi performa built-in, (2) perbaiki kosakata dokumentasi, (3) tambahkan fitur built-in baru, (4) buat directory examples/ dengan script PFK panjang yang fungsional

**Created:** 2026-12-12T12:37:33.125Z
**Agent:** Orchestrator

## Steps

1. [x] ✅ 🔄 AUDIT: identifikasi semua builtin yang terdaftar di lbaselib.c, lstrlib.c, ltablib.c, lmathlib.c, loslib.c, lbiolib.c, lutf8lib.c, ldebuglib.c, lcorolib.c, lweb.c — catat nama fungsi dan lokasi registrasi
2. [x] ✅ 🔄 PERFORMA: tambahkan __builtin_expect branch hints di VM hot paths (lvm.c), optimasi string interning di lstate.c/llex.c, gunakan luaL_Buffer di string concat/format
3. [x] ✅ 🔄 DOKUMENTASI: perbaiki kosakata di docs/SYNTAX.md, docs/README.md, docs/USAGE.md — ganti istilah informal dengan konsisten (interpreter/runtime/VM/builtin/upvalue/closure)
4. [x] BUILTIN BARU: tambahkan 8 fungsi baru — string.split/join/startswith/endswith, table.find/filter/map/reduce, math.clamp/lerp/dist, os.sleep_ms
5. [x] DIRECTORY examples/: buat 5 script panjang — (a) web_scraper.pfk fetch+parse HTML table, (b) json_config_loader.pfk parse+validate config file, (c) matrix_ops.pfk linear algebra demo dengan pretty print, (d) coroutine_pipeline.pfk producer-consumer dengan channel dan timeout pattern, (e) cli_todo_ap
6. [x] COMMIT & PUSH: git add docs/ src/ examples/, commit dengan pesan chore + feat:, push ke origin/main

## Notes

