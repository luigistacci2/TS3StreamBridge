# Roadmap — TS3StreamBridge

## Phase 1 — Feasibility Study & Protocol Verification (Completed)
- [x] Verify Windows x64 toolchain (Visual Studio C++/CMake/Ninja, Windows 11 SDK, Go 1.26, WebView2 Runtime, TS3 API 26)
- [x] Analyze reference repositories (`ts3client-pluginsdk`, `teamspeak-go`, `teamspeak-js`, `ts3video`, `teamspeak6-server`, `pion/webrtc`)
- [x] Verify Architecture A infeasibility & select Architecture B
- [x] Verify `teamspeak-go/stream` unit tests (240/240 pass)
- [x] Verify live TS6 `STREAM_P2P` capability and WebRTC RTP signaling against TS6 Server `6.0.0-beta15.1`
- [x] Publish architecture, protocol analysis, and frozen IPC contract

## Phase 2 — Minimal Functional TS3 Plugin & Backend Foundation (Completed)
- [x] Implement `plugin/` (`ts3streambridge_win64.dll`, C++17 API 26, MSVC x64 `/MT`, zero Qt)
  - Server connect/disconnect, `STREAM_P2P` detection, channel & client tracking (coalesced snapshots)
  - Win32 `HWND_MESSAGE` main-thread Qt UI call marshaling (zero off-thread TS3 UI crashes)
  - Module-anchored binary/icon resolution via `GetModuleFileNameW` (independent of CWD or empty `getPluginPath`)
  - Context menus, global menu, hotkeys, `/ts3streambridge` chat command, sanitized BBCode `infoData`, green menu icon (`plugins/ts3streambridge/stream_live.png`)
  - Job-Object supervised backend launcher + fail-closed current-user DACL `OVERLAPPED` Named Pipe IPC
- [x] Implement `backend/` (`ts3streambridge-backend.exe`, pure Go 1.26 `CGO_ENABLED=0`)
  - Full-duplex `OVERLAPPED` Named Pipe IPC client, persisted TS6 companion identity with PoW auto-upgrade, silenced/away channel-synced `teamspeak-go` client
  - Default `on_demand` mode (0 idle slots, debounced auto-disconnect, concurrent session reuse) + opt-in `always_sync` mode
  - Explicit error classification (server full, channel full, auth, permissions/flood, duplicate, timeout, unsupported)
- [x] Verify live plugin load, connect, menu, and channel sync in TS3 3.6.2

## Phase 3 — Receiving TS6 Streams (Completed & Live Verified)
- [x] Implement `viewer/` (`ts3streambridge-viewer.exe`, Native Win32 + Microsoft Edge WebView2 `1.0.3240.44`)
  - Embedded WebView2 Chromium WebRTC receiver (`RTCPeerConnection`, Trickle ICE, configurable STUN/TURN, strict answer-before-candidate ordering)
  - Resizable full-bleed viewer, true fullscreen (`F` / `F11` / `Esc` / double-click), audio volume/mute, optional WebRTC stats HUD (`I`)
  - Exact HRESULT diagnostic logging & verified Job Object E2E regression test
  - Strict pinned `127.0.0.1:<port>` origin security on `WM_COPYDATA` and permission callbacks
- [x] **Verified Live**: Official TeamSpeak 6 Client (`6.0.0-beta5.3`) -> TS3 via `ts3streambridge-viewer.exe` (video & audio)

## Phase 4 — Transmitting (Publishing) Streams (Completed & Live Verified)
- [x] Implement `capture/` (`ts3streambridge-capture.exe`, Native C++20 D3D11/WGC + WASAPI + static `libvpx` VP9/VP8 + Media Foundation NVENC H.264 + static `libopus v1.5.2`)
  - Monitor and single-window enumeration & capture (`--list-sources`) with official WGC borderless capture (`IsBorderRequired = false`)
  - D3D11 GPU scaling, aspect-preserving letterboxing, and BGRA->NV12 conversion
  - `libvpx` VP9 (`profile-id=0`, screen-content tuned, AVX2 SIMD) default for official TS6 Client interoperability, plus VP8 and NVENC H.264
  - System audio and Windows 11 per-application WASAPI process loopback -> 48 kHz stereo Opus
- [x] Implement `backend/` Pion WebRTC v4 publisher (1-to-N single-encode fanout, `m=video` PT 98 VP9/99 RTX first + mandatory `m=audio` PT 111 Opus second, strict `a=sendonly`, zero `a=cryptex`, RTCP PLI/FIR -> instant keyframe)
- [x] Verify real Chromium WebView2 `libwebrtc` VP9 decoding (`framesDecoded`, `1280x720`, `framesDropped=0`)
- [x] **Verified Live**: TS3 -> Official TeamSpeak 6 Client (`6.0.0-beta5.3`) sustained 1080p60 VP9 + Opus streaming

## Phase 5 — Integrated User Interface & TS3 Workflow (Completed)
- [x] Compact, modern dark TS3-coherent UI (`backend/internal/ui/web/`):
  - Main panel: Share Screen button, Available Streams list with Watch Stream button, conditional Stop Stream button, essential status indicator
  - Dedicated Share Screen modal (Monitor/Window, Audio, Resolution 720p–4K, 30/60 FPS)
  - Advanced Settings modal (video bitrate, Companion mode, hardware acceleration, borderless toggle, auto-follow channel, auto-accept viewers, local notifications toggle, WebRTC stats overlay, STUN/TURN & suffix)
  - Full-bleed viewer with discreet auto-hiding controls
- [x] Zero-slot TS3↔TS3 discovery (`TS3SB1` via `sendPluginCommand`), real-user stream association, automatic `requestInfoUpdate`, green monitor+Play menu icon, and toggleable local-only start/stop chat notifications

## Phase 6 — Optimization, Hardening & Stability (Completed)
- [x] Full security, concurrency, ABI, and WebRTC interop audits — all Critical, High, and key Medium/Low findings resolved
- [x] Hardware & VP9 capture benchmarks (1080p60/1440p60/4K30), low host RAM footprint (`~18 MB` viewer, `~17 MB` backend), and live signaling latency verification
- [x] Full rename to `TS3StreamBridge`, legacy config/identity migration, PII/secret sanitization, and complete English localization

## Phase 7 — Packaging & Distribution (Completed)
- [x] Reproducible dependency fetch (including TS3 Plugin SDK headers, WebView2, Opus, static `libvpx`), build, test, and dev-install scripts
- [x] Self-contained compressed `.ts3_plugin` archive (`dist/ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin`, verified ZIP magic `50 4B 03 04` and POSIX `/` paths)
- [x] Complete English documentation & test verification matrix
