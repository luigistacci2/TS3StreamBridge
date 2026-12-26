# Testing & Verification Matrix — TS3StreamBridge

This document strictly distinguishes **Unit Tests**, **Local Hardware & Integration Tests**, and **Live Real-World Tests** (executed against a self-hosted TeamSpeak 6 server configured via `TS3SB_LIVE_ADDR` and official TS3/TS6 clients). Nothing is marked verified unless actually executed and observed.

## 1. Unit Tests (Offline, Deterministic)

| Component | Command | Scope | Status |
| :--- | :--- | :--- | :--- |
| Reference `teamspeak-go/stream` | `go test ./stream/...` | Wire encoding, 9,150 B payload check, state machine, lifecycle, requests | **PASS** (240/240) |
| `backend/` Go packages & Viewer E2E | `go test -v ./...` & `go vet ./...` | `cmd/ts3streambridge-backend` (viewer path resolution), `config` (defaults, v1→v2 migration, legacy `ts6stream`→`ts3streambridge` migration, identity PoW), `ipc` (auth & concurrency), `publisher` (T3SB framing, VP9/VP8/H.264 SDP TS6 interop, RFC 9628 VP9 payloading), `sdp` (codec trim & 9,150 B budget), `session` (on-demand lifecycle, server-full & error classification, answer-before-candidate ordering, zero-slot peer discovery & real-user association), `ui` (HTTP/WS token & origin auth + real WebView2 Job Object E2E) | **PASS** |
| `plugin/` C++ DLL & Named Pipe | `build/plugin/ts3streambridge_plugin_test.exe` | `testJsonUtil`, `testPathResolutionUnit`, `testPeerProtocolUnit` (`TS3SB1` LIVE/STOP/SYNC), `testPipeAuthAndExchange`, `testPluginDllAbi` (API 26 + `ts3streambridge\stream_live.png` menu icon + `onPluginCommandEvent`/`onClientBanFromServerEvent`), `testPluginDllBackendResolutionRegression`, `testPluginTs6ConnectSequenceRegression` (`off_thread_violations=0`, zero-slot peer `infoData`, anti-spoof `STOP`, `notifications off`, `public_chat_calls=0`) | **PASS** |

## 2. Local Hardware & Integration Tests (Windows 11 x64)

| Test | Command / Setup | Observed Metrics | Status |
| :--- | :--- | :--- | :--- |
| **Capture, NVENC, VP9/VP8 & WGC Borderless Self-Test** | `ts3streambridge-capture.exe --self-test` | Hardware H.264 MFT (`15/15` frames, IDR), `libvpx VP9` (`10` frames + KF), `libvpx VP8` (`10` frames + KF), `borderless_access=allowed`, `borderless_active=true` | **PASS** |
| **VP9 RFC 9628 Payloading & Keyframe Test** | `go test -v -run TestRealVP9Capture_RFC9628Payloading ./internal/publisher` | `25/25` real `libvpx VP9` Profile-0 frames parsed by `vp9.Header.Unmarshal`, `2` keyframes (incl. stdin `KEYFRAME`), RFC 9628 RTP packets verified (`I=1, B=1, E=1, V=1 1280x720`), `enc_fails=0`, clean `STOP` exit | **PASS** |
| **VP9 1080p60 @ 6 Mbps + System Opus Benchmark** | 1440p monitor → D3D11 GPU 1080p + `libvpx VP9` + WASAPI Opus (3 s) | `148` VP9 frames (`enc_fails=0`), `128` Opus frames, `~0.55` CPU cores, `255 MB` RAM, `WGC_BORDERLESS active=1`, `exit=0` | **PASS** |
| **Window + Win11 Process Loopback** | `ts3streambridge-capture.exe --source-type window --audio-mode app --audio-pid <pid>` | Clean HW/VP9 video + WASAPI process loopback Opus frames, `enc_fails=0`, clean stdin `STOP` exit | **PASS** |
| **NVENC 1080p60 / 1440p60 / 4K30 Benchmarks** | Monitor capture (3 s runs, discrete NVIDIA GPU) | 1080p60: `150/150` frames (`69.2 MB` RAM); 1440p60: `159/159` frames (`71.3 MB` RAM); 4K30: `79/79` frames (`78.4 MB` RAM); `enc_fails=0` | **PASS** |
| **WebView2 Real Initialization & WS Bridge E2E** | `go test -v -run TestViewerWebView2 ./internal/ui` | Verifies COM STA `S_OK`, WebView2 Runtime detection, Environment/Controller creation inside `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, `NavigationCompleted success=true`, WebSocket bridge & bidirectional `list_sources` RPC | **PASS** |
| **`.ts3_plugin` Package & Qt5 PNG Verification** | `scripts/package-ts3plugin.ps1` + ZIP & Qt5 `QImage` check | `dist/ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin`, ZIP magic `50 4B 03 04`, POSIX `/` paths (`plugins/ts3streambridge/stream_live.png`), PNG decoded cleanly by TS3 3.6.2 `Qt5Gui.dll` (`5.15.2`, `32x32`, `depth=32`) | **PASS** |

## 3. Live Real-World Tests (TeamSpeak 6 Server `6.0.0-beta15.1`)

Set `$env:TS3SB_LIVE_ADDR = "<host:port>"` (or pass `-ServerAddr`) before running live tests. No server addresses or credentials are stored in source code.

| Test | Command / Setup | Observed Live Results | Status |
| :--- | :--- | :--- | :--- |
| **Live Capability Probe** | `go run ./cmd/probe -addr $env:TS3SB_LIVE_ADDR` | Server `6.0.0-beta15.1`, `uid_algo=sha256`, `extensions=[FILETIME STREAM_P2P]`, silenced companion & clean disconnect | **PASS** |
| **Live Plugin IPC ↔ Backend ↔ TS6 (On-Demand)** | `scripts/test.ps1 -Live` (C++ live IPC test) | Confirmed idle `on_demand` keeps 0 companion connections on `server_connected`, then connects cleanly on `refresh_streams`; `off_thread_violations=0` | **PASS** |
| **Live VP9 + Opus WebRTC E2E (Pion)** | `go test -v -tags live ./internal/publisher -run TestLive_PublishAndReceiveNVENC` | Offer `~1.86 KB` (`98 VP9/90000`, `profile-id=0`, `99 rtx`, `111 opus`, no `a=cryptex`, `m=video` first, `a=sendonly`), ICE connected, `WGC_BORDERLESS active=1`, PLI received, VP9 + Opus RTP packets delivered | **PASS** |
| **Live VP9 → Real WebView2 Chromium Decode E2E** | `go test -v -tags live -run TestLive_NVENC_PublisherToRealWebView2Chromium ./internal/ui` | Full live pipeline into real `ts3streambridge-viewer.exe` (WebView2 Chromium `libwebrtc`, on-demand mode): `codec=video/VP9`, `framesDecoded >= 10`, `framesDropped=0`, `1280x720`, `total_lost=0`, audio RTP received | **PASS** |
| **Official TS6 Client → TS3 Viewer** | Official `TeamSpeak.exe` (`6.0.0-beta5.3`) → TS3 `3.6.2` + `ts3streambridge-viewer.exe` | Verified live: video + audio playback from official TS6 Client works cleanly | **PASS (Verified Live)** |
| **TS3 Publisher → Official TS6 Client** | Start stream from TS3 plugin (VP9/Opus) → watch in official `TeamSpeak.exe` (`6.0.0-beta5.3`) | Verified live: sustained 45 s 1080p60 VP9 + WASAPI Opus (`2,400+` frames, `98 VP9/99 RTX/111 opus`, `total_lost=0`, `WGC_BORDERLESS active=true`, clean on-demand Companion disconnect) | **PASS (Verified Live)** |
