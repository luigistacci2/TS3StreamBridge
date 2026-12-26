# TS3StreamBridge v0.2.0-alpha.1 — Initial Public Release

> **Pre-release (Alpha):** This is the first public open-source release of **TS3StreamBridge**, bringing native TeamSpeak 6 (`STREAM_P2P`) screen sharing and streaming to the official TeamSpeak 3 client on Windows x64.

## Highlights

- **Bidirectional TS3 ↔ TS6 Streaming**: Watch streams started from official TeamSpeak 6 clients directly inside TeamSpeak 3, and share your screen or windows from TeamSpeak 3 to official TeamSpeak 6 clients and other TS3StreamBridge users.
- **Native TS6 Codec Interoperability**: Publishes VP9 (`profile-id=0`, screen-content tuned via static `libvpx`) and VP8 video alongside 48 kHz stereo Opus audio over WebRTC P2P (`STREAM_P2P`), while receiving VP9, VP8, AV1, and H.264 with hardware decoding via Microsoft Edge WebView2.
- **Windows Graphics Capture & Audio Sharing**: Multi-monitor and single-window capture with official borderless WGC (`IsBorderRequired = false` when permitted by Windows), D3D11 GPU-assisted scaling, and system or Windows 11 per-application WASAPI loopback audio.
- **On-Demand Companion (Zero Idle Slots)**: Consumes **0 additional server slots while idle**. The silenced/away Companion connects automatically when watching, refreshing, or sharing a stream, reuses a single session across concurrent watch/publish activity, and disconnects cleanly once all sessions end.
- **Zero-Slot TS3↔TS3 Discovery & Local Notifications**: TS3StreamBridge peers discover each other at zero extra slots via `sendPluginCommand`, bind streams to the real TS3 user, display a green monitor+Play icon in context menus and live status in TS3 InfoData, and support optional local-only start/stop notifications.
- **Compact Dark UI & Full-Bleed Viewer**: Lightweight dark panel with dedicated Share Screen and Advanced Settings modals, resizable full-bleed viewer, discreet auto-hiding controls, fullscreen (`F` / `F11` / `Esc` / double-click), and optional WebRTC stats overlay (`I`).

## Download & Installation

1. Download **`ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin`** and **`SHA256SUMS.txt`** from the assets below.
2. *(Optional)* Verify the file checksum:
   ```powershell
   Get-FileHash .\ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin -Algorithm SHA256
   ```
3. Double-click `ts3streambridge-0.2.0-alpha.1-win64.ts3_plugin` to install via the official TeamSpeak 3 Package Installer.
4. Restart TeamSpeak 3 (or click **Tools → Options → Addons → Plugins → Reload All**).

## System Requirements

- Windows 10/11 x64 (Windows 11 recommended for borderless capture and per-application WASAPI audio loopback)
- TeamSpeak 3 Client x64 (`3.6.x`, Plugin API 26)
- Microsoft Edge WebView2 Runtime x64 (pre-installed on Windows 11)
- A TeamSpeak 6 server advertising `STREAM_P2P` (no server-side plugin or modifications required)

## Known Limitations (Alpha)

- Requires a TeamSpeak 6 server supporting `STREAM_P2P`; legacy TeamSpeak 3 servers are not supported.
- The streaming Companion occupies 1 temporary server slot while actively watching, refreshing, or publishing a stream and is visible in the server client list (muted/deafened/away). If the server is full, streaming cannot start.
- Windows x64 only in this release.
- P2P WebRTC streaming may expose participant IP addresses unless a TURN relay is configured.
- Unofficial, independent open-source project not affiliated with TeamSpeak Systems GmbH.

## Verification Summary

- Clean Release x64 build (`-trimpath`, `/d1trimfile`, `/DEBUG:NONE`, static `/MT` CRT — zero local user paths or PDB strings embedded, standard Windows OS DLL imports only).
- Verified with automated Go unit tests, C++ API-26 ABI/pipe/connect regression tests, real WebView2 Job Object E2E tests, VP9 RFC 9628 payloading tests, and live bidirectional interoperability tests against TeamSpeak 6 Server `6.0.0-beta15.1` and official TeamSpeak 6 Client `6.0.0-beta5.3`.
