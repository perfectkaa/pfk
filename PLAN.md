# Plan: Tambah 12 built-in baru yang berguna dan konsisten dengan konvensi stack PFK, lalu test + docs

**Created:** 2026-12-11T11:30:15.877Z
**Agent:** Orchestrator

## Steps

1. [ ] 1. Baca sisa lbaselib.c (tostring/tonumber) & tail luaopen_table/luaopen_string untuk integrasi bersih
2. [ ] 2. Implementasi math: lcm, gcd, degrees/radians alias sudah ada -> gcd/lcm
3. [ ] 3. Implementasi os: now (epoch float), sleep, hostname, getcwd
4. [ ] 4. Implementasi table: keys, values, filter, map
5. [ ] 5. Implementasi base global: type2(v)->string, unpack, shallowcopy, isnumber, isstring, isboolean, isnil, isfunction, istable, isinteger
6. [ ] 6. Build + tulis tests/test_builtins3.pfk + daftarkan di Makefile
7. [ ] 7. Update docs/SYNTAX.md stdlib tables
8. [ ] 8. make test penuh, commit, push

## Notes

