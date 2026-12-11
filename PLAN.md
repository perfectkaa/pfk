# Plan: Wrap encrypted bytes as text tokens [PFK][xHH][xHH]... (v3 wire format) for Encrypt/EncryptFile, keep Decrypt/LoadEncrypt backward-compatible with raw v2 and base64 v1, test + push

**Created:** 2026-12-11T08:58:38.112Z
**Agent:** Orchestrator

## Steps

1. [ ] Add cipher_encode_text/cipher_decode_text helpers in src/lstrlib.c ([PFK] prefix + one [xHH] token per raw byte, ws-tolerant, case-insensitive hex)
2. [ ] Wire v3 into cipher_text_has_magic + cipher_decrypt_text; make Encrypt/EncryptFile emit v3 text instead of raw binary
3. [ ] Update/create tests asserting exact [PFK][x89]... shape, length, roundtrip, tamper, legacy v1/v2 compat
4. [ ] Build, run make test, update docs/SYNTAX.md, commit + push to github

## Notes

