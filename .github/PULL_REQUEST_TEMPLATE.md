## Summary

Describe the changes in this pull request and why they are needed.

## Checklist

- [ ] Uses only official TeamSpeak 3 Plugin API 26 (no binary patching, DLL injection, or Qt ABI coupling)
- [ ] Preserves on-demand Companion behavior (0 extra server slots while idle)
- [ ] All user-facing text, logs, comments, and docs are in English
- [ ] No personal IP addresses, credentials, `identity.key`, or local user paths committed
- [ ] Documentation / `docs/IPC_CONTRACT.md` updated if interfaces changed

## Verification Performed

Explicitly state which tests you ran:
- [ ] `scripts/build.ps1` (Release x64)
- [ ] `scripts/test.ps1` (Go unit tests, `go vet`, C++ plugin tests, WebView2 E2E, capture self-test)
- [ ] Live TeamSpeak 6 server testing (optional — specify direction: TS6→TS3, TS3→TS6, TS3↔TS3)
