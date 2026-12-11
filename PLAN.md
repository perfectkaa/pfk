# Plan: Wrap encrypted bytes as text tokens [PFK][xHH][xHH]... (v3 wire format) for Encrypt/EncryptFile, keep Decrypt/LoadEncrypt backward-compatible with raw v2 and base64 v1, test + push

**Created:** 2026-12-11T08:58:38.112Z
**Agent:** Orchestrator

## Steps

1. [x] Add cipher_encode_text/cipher_decode_text helpers in src/lstrlib.c ([PFK] prefix + one [xHH] token per raw byte, ws-tolerant, case-insensitive hex)
2. [x] Wire v3 into cipher_text_has_magic + cipher_decrypt_text; make Encrypt/EncryptFile emit v3 text instead of raw binary
3. [x] ✅ Update/create tests asserting exact [PFK][x89]... shape, length, roundtrip, tamper, legacy v1/v2 compat
   └─ tests/test_crypto_text.pfk added, registered in Makefile; full make test green
4. [x] ✅ Build, run make test, update docs/SYNTAX.md, commit + push to github
   └─ committed 5441ab5 + pushed to origin/main

## Notes

