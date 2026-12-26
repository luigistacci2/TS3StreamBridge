# Changelog

All notable changes to **TS3StreamBridge** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.2.0-alpha.2] — 2026-12-26

### Fixed
- **Eliminated TeamSpeak 3 voice echo / double audio when watching TS3 ↔ TS3 and TS3 → TS6 streams**:
  - System Audio loopback capture now uses Windows WASAPI Process Loopback (`PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE`) targeting TeamSpeak 3's process tree (`TS3SB_PARENT_PID` → `--exclude-pid`), filtering out both `ts3client_win64.exe` voice audio and child `ts3streambridge-viewer.exe` / WebView2 playback while preserving all other desktop/game/browser audio.
  - Per-application (`app`) audio capture now detects and suppresses audio if the selected window belongs to TeamSpeak 3, TS3StreamBridge's viewer, or an ancestor process of TeamSpeak 3 (such as `explorer.exe`), with process creation-time validation against Windows PID reuse, and no longer falls back to unfiltered system audio on failure.
  - Added high-resolution waitable timer pacing (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`), trailing PCM flush to prevent clicks/pops on silence transitions, MMCSS `"Pro Audio"` thread priority, automatic recovery on audio device changes (`AUDCLNT_E_DEVICE_INVALIDATED`), and stop-aware COM activation.
  - Prevented external WebSocket payloads from overriding the excluded PID (`ExcludeAudioPID` marked `json:"-"`).

## [0.2.0-alpha.1] — 2026-12-26

### Initial Public Pre-Release

#### Added
- **TeamSpeak 3 Plugin (`ts3streambridge_win64.dll`, API 26, Windows x64)**:
  - Pure C++17 `/MT` zero-Qt plugin shim with Win32 `HWND_MESSAGE` main-thread UI marshaling and module-anchored path resolution (`GetModuleFileNameW`).
  - Context menus (Client, Channel, Global) with original 32×32 green monitor + Play menu icon (`plugins/ts3streambridge/stream_live.png`), hotkeys, `/ts3streambridge` slash commands, and BBCode-sanitized `infoData` status.
  - Zero-slot TS3↔TS3 stream discovery (`TS3SB1` via `sendPluginCommand`), real-user stream association, automatic `requestInfoUpdate`, and toggleable local-only start/stop chat notifications.
  - Win32 Job Object backend supervision (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`) and fail-closed current-user DACL `OVERLAPPED` Named Pipe IPC.
- **TS6 Streaming Companion & WebRTC Publisher (`ts3streambridge-backend.exe`, Pure Go 1.26)**:
  - Native TeamSpeak 6 `STREAM_P2P` signaling via `teamspeak-go` with dedicated persisted Companion identity (automatic PoW security-level upgrade) and full voice silencing (input/output muted, no audio hardware, away).
  - **On-demand default mode** (0 extra server slots while idle, concurrent watch + publish Companion reuse, atomic debounced idle disconnect) plus opt-in `always_sync` mode.
  - Structured connection error classification distinguishing full server slots (no infinite retries), full channel, authentication, permissions/anti-flood, duplicate clones, timeouts, and non-TS6 servers.
  - Pion WebRTC v4 1-to-N single-encode publisher offering native TS6-compatible `VP9` (`profile-id=0`, PT `98`, RTX `99`) + `Opus` (`111`), plus `VP8` and `H.264` options, RTCP PLI/FIR keyframe triggers, and live bitrate updates.
  - Automatic non-destructive legacy configuration/identity migration.
- **Native WebView2 Viewer & Compact Dark UI (`ts3streambridge-viewer.exe`)**:
  - Hardware-accelerated WebRTC stream playback (VP9, VP8, AV1, H.264) via Microsoft Edge WebView2 inside a lightweight native Win32 host.
  - Simplified dark TS3-coherent main panel, dedicated Share Screen modal, Advanced Settings modal, full-bleed resizable viewer with auto-hiding controls, fullscreen (`F` / `F11` / `Esc` / double-click), and optional WebRTC stats HUD (`I`).
  - Strict loopback `127.0.0.1` origin pinning and detailed `HRESULT` diagnostics.
- **Windows Capture & Encoding Worker (`ts3streambridge-capture.exe`)**:
  - Multi-monitor and single-window Windows Graphics Capture (WGC) with official borderless capture (`GraphicsCaptureSession.IsBorderRequired = false` via `GraphicsCaptureAccess.RequestAccessAsync(Borderless)`).
  - D3D11 GPU scaling, aspect-preserving letterboxing, and BGRA→NV12 conversion.
  - Statically linked `libvpx` VP9/VP8 (AVX2 SIMD, screen-content tuned), Media Foundation Hardware H.264 MFT (NVENC + software fallback), and WASAPI System & Windows 11 Per-Application Process Loopback encoded with statically linked `libopus v1.5.2`.
- **Distribution, Packaging & CI**:
  - Self-contained `.ts3_plugin` package (`ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin`) with `SHA256SUMS.txt` and bundled `LICENSE.txt` / `THIRD_PARTY_NOTICES.txt`.
  - Privacy-hardened Release builds (`-trimpath`, `/d1trimfile`, `/DEBUG:NONE`, static `/MT` CRT).
  - GitHub Actions CI workflow for reproducible Windows x64 builds, Go/C++ tests, secret scanning, and artifact verification.
