# Plan: Add encryption/encoding string methods: base64, hex, sha256, md5, crc32, xor, dump/undump

**Created:** 2026-12-11T05:54:39.407Z
**Agent:** Orchestrator

## Steps

1. [ ] Implement C functions in src/lstrlib.c: b64 encode/decode, hex encode/decode, sha256, md5, crc32, crc32b, fnv1a, xorkey, aeslike, encrypt, decrypt, dump, undump, escape, unescape
2. [x] ✅ 🔄 Fix SHA-256 compression loop (missing a=t1+t2) and rotr32
3. [x] ✅ Fix MD5 padding + output endianness + digest output
4. [x] ✅ Fix crc32b seed
5. [x] ✅ 🔄 Add tests/test_strdump.pfk + Makefile registration
6. [x] ✅ Run full test suite, verify all hashes against known vectors
7. [x] ✅ 🔄 Update docs/SYNTAX.md stdlib reference
8. [ ] 🔄 git commit + push

## Notes

