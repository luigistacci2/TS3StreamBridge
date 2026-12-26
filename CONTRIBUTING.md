# Contributing to TS3StreamBridge

Thank you for your interest in contributing to **TS3StreamBridge**! Bug reports, documentation improvements, compatibility testing, and pull requests are all welcome.

## Project Principles

To keep the plugin safe, stable, and respectful of TeamSpeak users and servers, all contributions must adhere to the following rules:

1. **Official TS3 Plugin API 26 Only**: Do not patch the TeamSpeak 3 binary, inject DLLs, hook internal Qt5/clientlib symbols, or modify server groups/permissions automatically.
2. **Zero Qt ABI Coupling**: `plugin/` (`ts3streambridge_win64.dll`) must remain pure C++17 with static CRT (`/MT`) and zero Qt dependencies. Any Qt-backed `TS3Functions` call must be marshaled onto TS3's main GUI thread via `postToMainThread`.
3. **No License or Slot Bypass**: Respect TeamSpeak server slot limits, authentication, bans, and permissions. Preserve on-demand Companion behavior (zero extra slots while idle).
4. **No Personal Data or Secrets**: Never commit real server IP addresses, credentials, passwords, TeamSpeak `identity.key` files, local user paths, or logs. Use environment variables (e.g. `TS3SB_LIVE_ADDR`) for optional live tests and RFC 5737 documentation IPs (`198.51.100.x`) in unit tests.
5. **Preserve Bidirectional Interoperability**: Changes to WebRTC SDP, capture, or signaling must not regress either Official TS6 → TS3 viewing or TS3 → Official TS6 publishing.

## Development Setup (Windows 11 x64)

### Prerequisites
- Visual Studio 2022 or newer with the **Desktop development with C++** workload (MSVC x64, CMake, Ninja, and vcpkg)
- Windows 11 SDK (`10.0.22621.0` or newer)
- Go 1.26+
- Microsoft Edge WebView2 Runtime (x64)

### Build & Test Locally

```powershell
# 1. Fetch reproducible build dependencies and compile all 4 components (Release x64)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1

# 2. Run Go unit tests, WebView2 E2E test, VP9 RFC 9628 test, C++ plugin tests, and capture self-test
powershell -ExecutionPolicy Bypass -File scripts/test.ps1

# 3. Optional: run live integration tests against your own TeamSpeak 6 server
$env:TS3SB_LIVE_ADDR = "ts6.example.com:9987"
powershell -ExecutionPolicy Bypass -File scripts/test.ps1 -Live

# 4. Install locally into %APPDATA%\TS3Client\plugins
powershell -ExecutionPolicy Bypass -File scripts/install-dev.ps1

# 5. Build redistributable .ts3_plugin archive and SHA256SUMS.txt
powershell -ExecutionPolicy Bypass -File scripts/package-ts3plugin.ps1
```

## Coding & Review Guidelines

- **Go (`backend/`)**: Run `go vet ./...`, `go vet -tags live ./...`, and `go test -count=1 ./...`. Keep `CGO_ENABLED=0`.
- **C++ (`plugin/`, `viewer/`, `capture/`)**: Keep `/W4` clean on MSVC x64 `/MT`. Never let C++ exceptions escape `extern "C"` plugin exports.
- **IPC Contract**: Any change to Named Pipe messages, `TS3SB1` peer commands, `T3SB` capture framing, or WebSocket payloads must be documented in [docs/IPC_CONTRACT.md](docs/IPC_CONTRACT.md) and covered by unit tests.
- **English Only**: All user-facing strings, logs, code comments, and docs must be in clear, natural English.

## Submitting a Pull Request

1. Fork the repository and create a feature or fix branch from `main`.
2. Make focused commits with clear messages.
3. Verify `scripts/build.ps1` and `scripts/test.ps1` pass locally.
4. Open a Pull Request using the PR template and clearly distinguish unit tests, local hardware tests, and live TeamSpeak 6 tests you ran.
