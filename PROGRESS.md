# Engineering Progress Log — TS3StreamBridge

## Phase 1 — Feasibility Study & Live Protocol Verification
- Audited Windows 11 x64 build toolchain (MSVC, CMake, Ninja, Windows 11 SDK, Go 1.26, Microsoft Edge WebView2 Runtime, TS3 Client API 26).
- Analyzed reference repositories (`ts3client-pluginsdk`, `teamspeak-go`, `teamspeak-js`, `ts3video`, `teamspeak6-server`, `pion/webrtc`) and documented findings in [docs/analysis/sdk_and_ts3video.md](docs/analysis/sdk_and_ts3video.md) and [docs/analysis/ts6_protocol_and_repos.md](docs/analysis/ts6_protocol_and_repos.md).
- Ruled out **Architecture A** via public API-26 SDK; selected **Architecture B** and froze [docs/IPC_CONTRACT.md](docs/IPC_CONTRACT.md).
- Verified `teamspeak-go/stream` unit tests (240/240 PASS) and live `STREAM_P2P` signaling against TeamSpeak 6 Server `6.0.0-beta15.1`.

## Phases 2–5 & 7 — Core Plugin, Backend, Viewer, Capture & Packaging
- **TS3 API-26 Plugin (`plugin/`)**: Built pure C++17 `/MT` zero-Qt DLL (`ts3streambridge_win64.dll`), fail-closed current-user DACL `OVERLAPPED` Named Pipe server, Win32 Job Object backend supervisor, context/global menus, hotkeys, slash commands, sanitized BBCode `infoData`, and unit/ABI/regression tests.
- **Pure-Go Backend (`backend/`)**: Built `internal/config`, `internal/sdp`, `internal/ipc` (`FILE_FLAG_OVERLAPPED`), `internal/session` (silenced/away companion, PoW identity auto-upgrade, channel sync), `internal/ui` (authenticated loopback HTTP/WS server + embedded UI), `internal/publisher` (Pion WebRTC v4 single-encode 1-to-N fanout), and `cmd/ts3streambridge-backend`.
- **WebView2 Viewer (`viewer/`)**: Built native Win32 + statically linked `Microsoft.Web.WebView2` (`1.0.3240.44`) viewer with dark titlebar, `WM_COPYDATA` single-instance reuse (pinned loopback origin), `F11`/`Esc` accelerators, and hardware-accelerated WebRTC playback (`~18 MB` host RAM).
- **Capture Worker (`capture/`)**: Built C++20 `/MT` worker supporting Windows Graphics Capture (monitors & individual windows), D3D11 GPU scaling/color conversion, Media Foundation Hardware H.264 MFT (NVENC + software fallback), WASAPI System & Windows 11 Per-Application Process Loopback, and statically linked `libopus v1.5.2`.
- **Security & Concurrency Audit**: Completed full code audit ([docs/analysis/code_review.md](docs/analysis/code_review.md)) and fixed all 4 Critical, 13 High, and key Medium/Low findings (safe overlapped I/O cancellation, handle-reuse race fix, ICE trickle context cleanup, stdin thread join via `CancelSynchronousIo`, pinned viewer origin, BBCode escaping, MFT credit recovery, COM teardown order).

## Stability Fixes (TS3 3.6.2 Load, Connect & WebView2 Init)
- **Module-Anchored Path Resolution**: Fixed plugin startup when `getPluginPath()` returns empty or CWD differs from the plugins folder by anchoring DLL/backend/icon resolution to `GetModuleHandleExW` + `GetModuleFileNameW` ([plugin/src/path_util.h](plugin/src/path_util.h)) and anchoring viewer/capture lookup in Go to `os.Executable()`.
- **Main-Thread Qt5 UI Marshaling**: Fixed TS3 3.6.2 connect crash (`0xC0000005` in `Qt5Gui.dll`) caused by invoking `requestInfoUpdate` from the IPC worker thread. Added a hidden Win32 `HWND_MESSAGE` dispatcher (`postToMainThread`, coalesced `scheduleServerInfoUpdate` and `scheduleClientsSnapshot`), null-checked all `TS3Functions` pointers, wrapped `extern "C"` exports in `try/catch`, and hardened `DllMain(DLL_PROCESS_DETACH)`.
- **WebView2 Environment Options & Diagnostics**: Fixed `0x80070057 (E_INVALIDARG)` WebView2 initialization failure by using official `Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>()` (`WebView2EnvironmentOptions.h`), added detailed `HRESULT` logging (`%LOCALAPPDATA%\TS3StreamBridge\viewer.log`), verified writable `UserDataFolder` with temp fallback, and added real WebView2 Job Object E2E regression tests.

## Bidirectional Official TS6 Client Interop (VP9 + On-Demand + Borderless + Compact UI)
- **TS6 → TS3 Reception**: Verified live video and audio playback from official TeamSpeak 6 Client (`6.0.0-beta5.3`) into TeamSpeak 3.
- **TS3 → TS6 Publishing (Root-Cause Fix for Black Video)**:
  - Fixed Unified Plan SDP structure for official TS6 Client (`m=video` `mid:0` first, `m=audio` `mid:1` second, strict `a=sendonly`, zero `a=cryptex`, `a=ice-options:trickle`, `sdes:mid` on both media sections, RFC-4588 `video/rtx` without invalid `a=rtcp-fb`, 500 ms DTX Opus keepalive when muted).
  - Identified that official TS6 Client `6.0.0-beta5.3`'s `InternalDecoderFactory` rejects H.264 and natively decodes `VP9` (`profile-id=0`, PT `98`, RTX `99`), `AV1`, and `VP8`.
  - Built static `libvpx` (`x64-windows-static`, `/MT`, AVX2 SIMD) via `vcpkg`, implemented GPU-assisted `VpxEncoder` (`capture/src/vpx_encoder.{h,cpp}`), switched publisher default to native `VP9` (`98`, `profile-id=0`, RTX `99`) + `Opus` (`111`), and verified both Chromium 159 `libwebrtc` real decoding (`framesDecoded=10/10`, `1280x720`) and sustained live 1080p60 VP9 + Opus streaming to official TeamSpeak 6 Client (`total_lost=0`).
- **On-Demand Default & Server-Full Handling**:
  - Made `on_demand` the default mode (0 extra slots while idle, shared Companion reuse across concurrent sessions, atomic `disconnectIfIdle` debounced teardown).
  - Implemented structured `CompanionError` classification (`server_full`, `channel_full`, `auth`, `permissions`, `duplicate`, `timeout`, `unsupported`) with clear messaging and zero infinite retries.
- **Official WGC Borderless Capture**:
  - Implemented `GraphicsCaptureAccess::RequestAccessAsync(Borderless)` + `GraphicsCaptureSession::IsBorderRequired(false)` with graceful fallback when denied/unsupported.
- **Compact Dark UI**:
  - Simplified panel to Share Screen button, Available Streams list with Watch Stream, conditional Stop Stream button, essential status badge, dedicated Share Screen modal, Advanced Settings modal, and full-bleed viewer with discreet auto-hiding controls.

## TS3 Menu Icon, Zero-Slot TS3↔TS3 Discovery & Local Notifications
- Created original 32×32 HiDPI green monitor + Play PNG (`plugin/assets/stream_live.png`) and verified TS3 3.6.2's `_win64`-stripped menu icon path (`plugins\ts3streambridge\stream_live.png`) directly against TS3's `Qt5Gui.dll` (`5.15.2`).
- Implemented zero-slot TS3↔TS3 stream announcements (`TS3SB1|LIVE|STOP|SYNC`) over `sendPluginCommand`, real-user association (`RealCLID`/`RealUID`/`RealNick`), automatic `requestInfoUpdate`, and toggleable local-only start/stop chat notifications (`local_stream_notifications` + `/ts3streambridge notifications on|off`).

## Project Rename, Sanitization & Full English Localization (`0.2.0-alpha.1`)
- Renamed all components, binaries, IPC pipes, environment variables, slash commands (`/ts3streambridge`), directories, scripts, and `.ts3_plugin` package to **TS3StreamBridge** (`0.2.0-alpha.1`).
- Added automatic non-destructive config/identity migration (`ts6stream` → `ts3streambridge`) and legacy plugin binary cleanup in `scripts/install-dev.ps1`.
- Translated all UI strings, context menus, error messages, notifications, logs, scripts, and documentation into natural professional English.
- Removed all personal IPs, usernames, local paths, and environment-specific metadata into a clean repository history verified with Gitleaks and independent review.
