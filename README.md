# TS3StreamBridge

**Bringing native TeamSpeak 6 screen sharing and streaming to TeamSpeak 3 through an unofficial open-source plugin.**

[![CI](https://github.com/luigistacci2/TS3StreamBridge/actions/workflows/ci.yml/badge.svg)](https://github.com/luigistacci2/TS3StreamBridge/actions/workflows/ci.yml)
[![Version](https://img.shields.io/badge/release-v0.2.0--alpha.2-orange.svg)](https://github.com/luigistacci2/TS3StreamBridge/releases/tag/v0.2.0-alpha.2)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6.svg)](#system-requirements)
[![TS3 Plugin API](https://img.shields.io/badge/TS3%20Plugin%20API-26-22c55e.svg)](#compatible-teamspeak-versions)

[![Download Latest Alpha — Windows x64](https://img.shields.io/badge/Download_Latest_Alpha_%E2%80%94_Windows_x64-v0.2.0--alpha.2-238636?style=for-the-badge)](https://github.com/luigistacci2/TS3StreamBridge/releases/download/v0.2.0-alpha.2/ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin)

[Release Notes & Changelog](https://github.com/luigistacci2/TS3StreamBridge/releases/tag/v0.2.0-alpha.2)

---

## Overview

**TS3StreamBridge** adds native **TeamSpeak 6 (`STREAM_P2P`)** screen sharing and stream viewing directly to the classic **TeamSpeak 3** client while keeping TeamSpeak 3 completely unchanged for everything it does best:

- Native voice communication, microphone, and push-to-talk
- Channels, chat, permissions, and server management
- Lightweight footprint and fast startup

No binary patching, no DLL injection, no undocumented hooks, and **no server-side plugins or server modifications** are required. TS3StreamBridge uses TeamSpeak 3's official Plugin API 26 alongside an isolated, on-demand companion backend that handles TeamSpeak 6 stream signaling and WebRTC media.

> **Disclosure:** This project (code, documentation, and tests) was built with AI assistance.

---

## Key Features

- **Native TS6-compatible screen sharing in TS3** via the official `STREAM_P2P` signaling protocol
- **Bidirectional TS3 ↔ TS6 streaming** interoperable with the official TeamSpeak 6 client
- **VP9 and VP8 video support** (native TS6 `VP9` Profile 0 default via `libvpx`, plus `VP8` and optional Media Foundation `H.264`/NVENC; hardware-accelerated VP9/VP8/AV1/H.264 decoding via WebView2)
- **Opus audio** (48 kHz stereo low-latency encoding and playback)
- **Windows Graphics Capture (WGC)** with official borderless capture (`IsBorderRequired = false` when permitted by Windows)
- **Application and system audio sharing** (WASAPI system loopback automatically excluding TeamSpeak 3 and viewer audio via process-tree filtering to prevent voice echo, plus Windows 11 per-application process loopback)
- **GPU-assisted capture** (Direct3D 11 GPU scaling, aspect-preserving letterboxing, and color conversion)
- **WebRTC peer-to-peer streaming** (Trickle ICE, DTLS-SRTP, RTCP PLI/FIR keyframes, configurable STUN/TURN)
- **On-demand streaming companion** that connects automatically only when needed and disconnects when all sessions end
- **Zero additional server slots while idle** in default on-demand mode
- **Automatic stream discovery between plugin users** at zero extra server slots via `sendPluginCommand`, associating streams with the real TS3 user
- **Local stream notifications** (optional local-only start/stop notices in TS3 chat; never posts to public server or channel chat)
- **Multi-monitor support** plus individual window capture
- **Configurable resolution, frame rate, and bitrate** (720p, 1080p, 1440p, 4K; 30 or 60 FPS; 500–25,000 kbps with live bitrate adjustment)

### Verification Status

| Capability | Verification Method |
| :--- | :--- |
| **Official TS6 Client → TS3 viewing (video & audio)** | **Verified live manually** against official TeamSpeak 6 Client (`6.0.0-beta5.3`) and TeamSpeak 6 Server (`6.0.0-beta15.1`) |
| **TS3 → Official TS6 Client publishing (1080p60 VP9 + Opus)** | **Verified live manually** (sustained 45 s stream, `0` packet loss, WGC borderless active, clean on-demand disconnect) |
| **TS3 ↔ TS3 zero-slot discovery, real-user mapping & local notifications** | **Verified automatically** in C++ plugin regression tests (`TS3SB1` protocol, anti-spoof `STOP`, zero public chat calls) and Go unit tests |
| **WebView2 viewer init, page load, WS bridge & Chromium VP9 decode** | **Verified automatically** via real WebView2 Job Object E2E (`framesDecoded=12/12`, `framesDropped=0`, `1280×720`) |
| **On-demand Companion lifecycle & full-server handling** | **Verified automatically** via unit & live IPC integration tests |
| **Plugin ABI 26, menu icon (`stream_live.png`), path anchoring & main-thread UI safety** | **Verified automatically** in C++ regression suite (`off_thread_violations=0`) and directly against TS3 `3.6.2` `Qt5Gui.dll` |

See [TESTING.md](TESTING.md) for the complete testing matrix.

---

## Download

Pre-built Windows x64 packages are published on the [**GitHub Releases**](https://github.com/luigistacci2/TS3StreamBridge/releases) page:

- [**`ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin`**](https://github.com/luigistacci2/TS3StreamBridge/releases/download/v0.2.0-alpha.2/ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin) — TeamSpeak 3 Plugin installer package
- [**`SHA256SUMS.txt`**](https://github.com/luigistacci2/TS3StreamBridge/releases/download/v0.2.0-alpha.2/SHA256SUMS.txt) — SHA-256 verification checksum

*(Optional)* Verify the downloaded file before installing:

```powershell
Get-FileHash .\ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin -Algorithm SHA256
```

Compare the output hash against `SHA256SUMS.txt`.

---

## Quick Installation Guide

1. Download [**`ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin`**](https://github.com/luigistacci2/TS3StreamBridge/releases/download/v0.2.0-alpha.2/ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin) from [**GitHub Releases**](https://github.com/luigistacci2/TS3StreamBridge/releases/tag/v0.2.0-alpha.2).
2. **Double-click** the `.ts3_plugin` file to open the official TeamSpeak 3 Package Installer and click **Install**.
3. **Restart TeamSpeak 3** (or open **Tools → Options → Addons → Plugins** and click **Reload All**).
4. Confirm **TS3StreamBridge** appears enabled in your Plugins list.

### Uninstalling

- Open **Tools → Options → Addons → Plugins**, disable **TS3StreamBridge**, close TeamSpeak 3, and delete:
  - `%APPDATA%\TS3Client\plugins\ts3streambridge_win64.dll`
  - `%APPDATA%\TS3Client\plugins\ts3streambridge\`
  - `%APPDATA%\TS3Client\plugins\ts3streambridge_win64\`
- *(Optional)* To remove saved settings, logs, and Companion identity, also delete `%APPDATA%\TS3Client\ts3streambridge\` and `%LOCALAPPDATA%\TS3StreamBridge\`.

---

## Usage Guide

### Watching a Stream
1. Connect to a TeamSpeak 6 server (`STREAM_P2P` supported).
2. Either:
   - **Right-click a streaming user** in the channel tree → **Watch Stream** (marked with the green monitor+Play icon), or
   - Open **Plugins → TS3StreamBridge → Open TS3StreamBridge Panel** (or type `/ts3streambridge`) and click **Watch Stream**.
3. The on-demand Companion connects automatically if idle, opens the hardware-accelerated viewer window, and plays video + audio.
4. Closing the viewer automatically leaves the stream and disconnects the Companion after a brief grace period.

### Sharing Your Screen or a Window
1. Open **Plugins → TS3StreamBridge → Share Screen/Window...** (or click **Share Screen** in the panel).
2. Choose **Monitor** or **Window**, pick the target display/application, select **Audio Sharing** (*System Audio*, *Selected Window Audio* on Windows 11, or *No Audio*), **Resolution** (720p–4K), and **FPS** (30 or 60).
3. Click **Start Stream**. Official TeamSpeak 6 users and other TS3StreamBridge users can immediately join your stream.
4. Click **Stop Stream** (or use **Plugins → TS3StreamBridge → Stop Stream** / `/ts3streambridge stop`) when finished.

### Slash Commands & Shortcuts
- **TS3 Chat Commands**:
  - `/ts3streambridge` or `/ts3streambridge open` — Open the main panel
  - `/ts3streambridge start` — Open the Share Screen dialog
  - `/ts3streambridge stop` — Stop your active stream
  - `/ts3streambridge watch <client_id>` — Watch a specific client's stream
  - `/ts3streambridge refresh` — Refresh available streams on demand
  - `/ts3streambridge settings` — Open Advanced Settings
  - `/ts3streambridge notifications on|off` — Toggle local stream start/stop notices
  - `/ts3streambridge status` — Show local bridge status
- **TS3 Hotkeys**: Configure under **Tools → Options → Hotkeys → Plugins → TS3StreamBridge** (`open_panel`, `start_stream`, `stop_stream`).
- **Viewer Shortcuts**: `F` / `F11` / double-click (fullscreen), `M` (mute/unmute), `I` (toggle WebRTC stats overlay), `Esc` (exit fullscreen or close stream).

---

## System Requirements

- **OS**: Windows 10 or Windows 11 (64-bit / x64). Windows 11 (`22H2+`) is recommended for borderless capture (`IsBorderRequired = false`) and per-application WASAPI audio loopback.
- **WebView2 Runtime**: Microsoft Edge WebView2 Runtime x64 (pre-installed on Windows 11; [free download from Microsoft](https://developer.microsoft.com/en-us/microsoft-edge/webview2/) on Windows 10).
- **GPU**: Direct3D 11-capable GPU for GPU-assisted scaling and hardware video decoding.
- **Server**: A TeamSpeak 6 server supporting `STREAM_P2P` (no server-side add-on required).

---

## Compatible TeamSpeak Versions

| Component | Tested / Supported Versions |
| :--- | :--- |
| **TeamSpeak 3 Client** | Windows x64 `3.6.x` (tested on `3.6.2`, Plugin API 26) |
| **TeamSpeak 6 Server** | `6.0.0-beta15.1` (any TS6 server advertising `STREAM_P2P` in `virtualserver_capability_extensions`) |
| **Official TeamSpeak 6 Client** | `6.0.0-beta5.3` (bidirectional interop verified) |

---

## Building From Source

### Build Prerequisites (Windows 10/11 x64)
- Visual Studio 2022 or newer with **Desktop development with C++** (MSVC x64, CMake, Ninja, and `vcpkg`)
- Windows 11 SDK (`10.0.22621.0` or newer)
- Go `1.26+` (`CGO_ENABLED=0`)
- Git and `curl`

### Build, Test & Package Commands

```powershell
# 1. Fetch pinned build dependencies (TS3 Plugin SDK API 26 headers, WebView2 SDK, libopus v1.5.2, static libvpx)
#    and compile all 4 Release x64 components
powershell -ExecutionPolicy Bypass -File scripts/build.ps1

# 2. Run offline Go unit tests, WebView2 E2E test, VP9 RFC 9628 test, C++ plugin tests, and capture self-test
powershell -ExecutionPolicy Bypass -File scripts/test.ps1

# 3. Optional: run live integration tests against your own TeamSpeak 6 server
$env:TS3SB_LIVE_ADDR = "ts6.example.com:9987"
powershell -ExecutionPolicy Bypass -File scripts/test.ps1 -Live

# 4. Install locally into %APPDATA%\TS3Client\plugins (use -Uninstall to remove cleanly)
powershell -ExecutionPolicy Bypass -File scripts/install-dev.ps1

# 5. Generate dist/ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin and dist/SHA256SUMS.txt
powershell -ExecutionPolicy Bypass -File scripts/package-ts3plugin.ps1
```

> **Note on CI vs. Local Tests:** Public GitHub Actions runs all offline Go unit tests, `go vet`, C++ plugin ABI/IPC/connect regression tests, secret scanning, binary privacy checks, and `.ts3_plugin` packaging. Hardware-dependent tests (GPU/WGC capture, GUI WebView2 E2E) and live TeamSpeak 6 server tests (`-Live` with `TS3SB_LIVE_ADDR`) are designed to be executed locally.

---

## Architecture Overview

Because TeamSpeak 3's official Plugin API 26 cannot send or receive TeamSpeak 6 `STREAM_P2P` commands over TS3's built-in UDP control socket, TS3StreamBridge uses a clean, crash-isolated 4-component architecture:

```text
TeamSpeak 3 Client (ts3client_win64.exe — untouched voice/chat/channels)
 └── ts3streambridge_win64.dll (C++17, API 26, /MT, zero Qt)
      │ Authenticated Overlapped Named Pipe (current-user DACL + 256-bit token)
      ▼
 ts3streambridge-backend.exe (Pure Go 1.26, CGO_ENABLED=0)
  ├── teamspeak-go (On-demand muted/away TS6 STREAM_P2P Companion)
  ├── Pion WebRTC v4 (1-to-N single-encode VP9/VP8/Opus publisher)
  ├── Loopback HTTP/WS (127.0.0.1 + 256-bit token) ──► ts3streambridge-viewer.exe (Win32 + WebView2)
  └── Binary T3SB Stdout / Stdin Control ─────────────► ts3streambridge-capture.exe (WGC + D3D11 + libvpx + Opus)
```

For full architectural details, security design, and wire contracts, see [ARCHITECTURE.md](ARCHITECTURE.md) and [docs/IPC_CONTRACT.md](docs/IPC_CONTRACT.md).

---

## Troubleshooting

- **"Unable to start stream: the server is full."** — The TeamSpeak 6 server has reached its maximum client slot limit. TS3StreamBridge requires 1 temporary slot for its streaming Companion while actively watching or sharing.
- **No streams appear in the panel** — Click the **↻ Refresh** button in the top bar (in on-demand mode, official TS6 streams are discovered when the Companion connects on demand; TS3StreamBridge peers are discovered automatically at zero slots). Also confirm you are connected to a TeamSpeak 6 server (not a legacy TS3 server).
- **WebView2 initialization failed** — Install or repair the **Microsoft Edge WebView2 Runtime (x64)** and check `%LOCALAPPDATA%\TS3StreamBridge\viewer.log` for the exact diagnostic `HRESULT`.
- **Yellow border around captured screen** — Enable **Remove Windows yellow capture border (when permitted)** in **Advanced Settings**. Borderless capture requires Windows 11 (`22H2+`) and Windows capture access permission; on older Windows builds, the OS keeps the border.
- **P2P connection fails behind strict NAT/firewall** — Open **Advanced Settings → WebRTC Network (STUN / TURN)** and configure a TURN relay server.
- **Diagnostic logs** — Inspect `%APPDATA%\TS3Client\ts3streambridge\backend.log` and `%LOCALAPPDATA%\TS3StreamBridge\viewer.log`. Redact personal server addresses or nicknames before sharing logs.

---

## FAQ

**Does TS3StreamBridge modify TeamSpeak 3 or require a server plugin?**
No. It uses only the official TeamSpeak 3 Plugin API 26 and communicates with unmodified TeamSpeak 6 servers using the native `STREAM_P2P` protocol.

**Does the streaming Companion interfere with my microphone or voice audio?**
No. The Companion opens zero audio devices, transmits zero voice packets, and immediately sets itself input-muted, output-muted, hardware-disabled, and away so the server forwards zero voice traffic to it.

**Why does a second client (`YourNick [Stream]`) briefly appear while streaming?**
TeamSpeak 3's official Plugin SDK cannot send TS6 stream signaling over TS3's existing connection. TS3StreamBridge spawns a lightweight, silenced on-demand Companion strictly while you are watching, refreshing, or sharing a stream, and disconnects it automatically when you are done.

**Can I watch streams from users on the official TeamSpeak 6 client, and can they watch mine?**
Yes. Bidirectional interoperability (Official TS6 ↔ TS3) has been verified live using VP9 + Opus over WebRTC `STREAM_P2P`.

**Does it work on legacy TeamSpeak 3 servers?**
No. Streaming requires a TeamSpeak 6 server advertising `STREAM_P2P`. On legacy TS3 servers, TS3StreamBridge stays completely idle and never connects a Companion.

---

## Known Limitations

- **A TeamSpeak 6 server compatible with `STREAM_P2P` is required.**
- **Streaming on legacy TeamSpeak 3 servers is not supported.**
- **No additional server-side components need to be installed** on the TeamSpeak 6 server.
- **The Companion temporarily occupies 1 additional server slot** while actively watching, refreshing, or publishing a stream (0 extra slots while idle in default on-demand mode).
- **The Companion client is visible to other users** in the server list while connected (muted, deafened, and away).
- **Initial platform support is Windows x64 only** (Linux and macOS are not yet supported).
- **The project is in alpha (`v0.2.0-alpha.2`)**; official TeamSpeak 6 beta protocol updates may require plugin updates.
- **Peer-to-peer WebRTC streaming may expose your IP address to stream participants** unless a TURN relay is configured.
- **TS3StreamBridge is an independent, unofficial open-source project** and is not affiliated with or endorsed by TeamSpeak Systems GmbH.

---

## Contributing

Contributions, bug reports, and pull requests are welcome! Please read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a PR and [SECURITY.md](SECURITY.md) for reporting security issues.

---

## Credits & Third-Party Libraries

TS3StreamBridge is built on top of excellent open-source projects:

- [teamspeak-go](https://github.com/honeybbq/teamspeak-go) (MIT) — Pure-Go TeamSpeak 3/6 client & `STREAM_P2P` signaling protocol
- [Pion WebRTC](https://github.com/pion/webrtc) (MIT) — Pure-Go WebRTC v4 media & ICE/DTLS/SRTP stack
- [gorilla/websocket](https://github.com/gorilla/websocket) (BSD-2-Clause) — Local authenticated WebSocket bridge
- [libvpx](https://chromium.googlesource.com/webm/libvpx) (BSD-3-Clause) — Real-time VP9 & VP8 video encoding
- [Opus](https://github.com/xiph/opus) (BSD-3-Clause) — Low-latency 48 kHz stereo audio encoding
- [Microsoft Edge WebView2 SDK](https://developer.microsoft.com/en-us/microsoft-edge/webview2/) (BSD-3-Clause) — Hardware-accelerated Chromium WebRTC viewer host
- [TeamSpeak 3 Plugin SDK](https://github.com/teamspeak/ts3client-pluginsdk) (Proprietary, fetched at build time only for public API 26 C ABI headers)

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for full license texts and attributions.

---

## License

TS3StreamBridge's original source code is licensed under the **MIT License** — see [LICENSE](LICENSE) for details.
