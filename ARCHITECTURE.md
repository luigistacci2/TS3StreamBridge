# Architecture — TS3StreamBridge

## 1. Architecture A vs. Architecture B Feasibility Verdict

### Architecture A — Native Plugin Reusing Existing TS3 Connection: **INFEASIBLE**

Exhaustive inspection of `ts3client-pluginsdk` (API 26; see [docs/analysis/sdk_and_ts3video.md](docs/analysis/sdk_and_ts3video.md)) proves that the official TS3 Plugin SDK cannot speak the TeamSpeak 6 streaming protocol over the TS3 client's existing UDP control connection:

1. **No raw server command API**: All 230 function pointers in `struct TS3Functions` (`include/ts3_functions.h`) are fixed typed wrappers for legacy TS3 commands. None can send `setupstream`, `stopstream`, `joinstreamrequest`, `respondjoinstreamrequest`, `streamsignaling`, or `requeststreaminfo`.
2. **`sendPluginCommand` is client-to-client only**: `sendPluginCommand` / `ts3plugin_onPluginCommandEvent` strictly relay opaque payloads (max 8,192 bytes) between TS3 plugins (`PluginCommandTarget_*`); the server never interprets them as TS6 stream commands, and official TS6 clients do not receive them. (TS3StreamBridge leverages `sendPluginCommand` only for optional zero-slot TS3↔TS3 peer discovery.)
3. **`requestSendClientQueryCommand` is local ClientQuery only**: It dispatches to the local ClientQuery interface, not raw server commands.
4. **No generic server notification callback**: All 116 exports in `src/plugin.h` are fixed legacy callbacks; TS6 notifications (`notifystreamstarted`, `notifystreaminfo`, `notifyjoinstreamrequest`, `notifyrespondjoinstreamrequest`, `notifystreamsignaling`, `notifystreamstopped`, `notifystreamclientjoined`, `notifystreamclientleft`) are dropped by TS3's clientlib and never surfaced to plugins.
5. **Missing `client_is_streaming` property**: Neither `ClientProperties` (`public_definitions.h`) nor `ClientPropertiesRare` (`public_rare_definitions.h`) defines `client_is_streaming`.
6. **What IS available via API 26**: `VIRTUALSERVER_CAPABILITY_EXTENSIONS` IS readable via `getServerVariableAsString`, allowing the TS3 plugin to detect `STREAM_P2P` immediately before connecting any companion session.

Because modifying the TS3 binary or injecting hooks is strictly prohibited, **Architecture A is ruled out**.

---

### Architecture B — Thin C++ TS3 Plugin + Independent Go Backend + Native WebView2/VP9/Opus Media Stack: **SELECTED & IMPLEMENTED**

```
+-------------------------------------------------------------------+
| TeamSpeak 3 Client (ts3client_win64.exe, v3.6.2, Qt5, Voice/Chat) |
|   +-----------------------------------------------------------+   |
|   | ts3streambridge_win64.dll (C++17, API 26, /MT, ZERO Qt)   |   |
|   | - Detects connect/disconnect, STREAM_P2P, channel moves   |   |
|   | - Reads server host/port/pw, channel path/pw, client list |   |
|   | - Zero-slot TS3<->TS3 discovery via sendPluginCommand     |   |
|   | - Context/Global menus (green icon), Hotkeys, InfoData    |   |
|   | - HWND_MESSAGE main-thread Qt UI call marshaling          |   |
|   | - Manages backend lifecycle (Win32 Job Object)            |   |
|   +-----------------------------+-----------------------------+   |
+---------------------------------|---------------------------------+
                                  | Full-Duplex OVERLAPPED Windows Named Pipe
                                  | (Fail-Closed Current-User DACL + 256-bit Token)
                                  v
+-------------------------------------------------------------------+
| ts3streambridge-backend.exe (Pure Go 1.26, CGO_ENABLED=0, x64)    |
|   - teamspeak-go client + stream.Streams (TS6 STREAM_P2P)         |
|   - Dedicated persisted identity (auto PoW upgrade, no UID clone) |
|   - Immediately silenced: input/output muted, no HW, away         |
|   - On-Demand default (0 idle slots) or opt-in Always-Sync        |
|   - Structured server-full / auth / permission / timeout errors   |
|   - Pion WebRTC v4 publisher fanout (1 encode -> N viewers)       |
|   - Localhost HTTP/WebSocket control & signaling bridge           |
+--------------------+----------------------------------+-----------+
                     | Loopback Auth WS                 | Stdin Ctrl + Binary Stdout
                     | (127.0.0.1 + 256-bit Token)      | ('T3SB' 20-byte Framed VP9/Opus)
                     v                                  v
+--------------------------------------+  +--------------------------------------+
| ts3streambridge-viewer.exe           |  | ts3streambridge-capture.exe          |
| (Native Win32 + Edge WebView2)       |  | (Native C++20 Win32 / D3D11 / COM)   |
| - Chromium WebRTC receiver           |  | - Windows Graphics Capture (WGC)     |
|   (HW NVDEC/DXVA: VP9/VP8/AV1/H264)  |  |   (Monitor / Window + Borderless)    |
| - Opus decode + low-latency A/V sync |  | - D3D11 VideoProcessor BGRA->NV12    |
| - Compact dark UI + Full-bleed view  |  | - Static libvpx VP9/VP8 (AVX2 SIMD)  |
| - Resizable + Fullscreen (F/F11/Esc) |  | - Media Foundation HW H.264 MFT      |
| - Pinned 127.0.0.1:<port> origin     |  | - WASAPI System & Win11 Process      |
| - Active streams, Share Screen,      |  |   Loopback + static libopus v1.5.2   |
|   Watch/Stop, Advanced Settings UI   |  |                                      |
+--------------------------------------+  +--------------------------------------+
```

---

## 2. Design Rationale & Security Hardening

1. **Zero Qt ABI Risk & Main-Thread UI Safety**:
   - `ts3streambridge_win64.dll` links zero Qt libraries and compiles with `/MT`, completely avoiding ABI/CRT/Qt5 mismatches with TS3.
   - All Qt-backed `TS3Functions` calls (`requestInfoUpdate`, `printMessage`, `printMessageToCurrentTab`, `sendPluginCommand`, `getServerConnectInfo`, etc.) are strictly marshaled onto TS3's main GUI thread via a hidden Win32 `HWND_MESSAGE` dispatcher window (`postToMainThread`, coalesced `scheduleServerInfoUpdate`, `scheduleClientsSnapshot`), eliminating off-thread Qt5 crashes.
   - Plugin binary and icon paths are anchored to `GetModuleHandleExW` + `GetModuleFileNameW`, completely independent of the process working directory or empty `getPluginPath()` responses.
   - Menu icons follow TS3 3.6's `_win64`-stripping convention: `ts3streambridge_win64.dll` resolves icons from `plugins\ts3streambridge\stream_live.png`.
2. **Process Isolation & Clean Teardown**:
   - `ts3streambridge_win64.dll` supervises `ts3streambridge-backend.exe` inside a Win32 Job Object (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`), and the backend also monitors TS3's parent PID (`OpenProcess` + `WaitForSingleObject`), guaranteeing zero orphaned background processes.
   - `ts3streambridge-capture.exe` runs with `CREATE_NO_WINDOW` and shuts down deterministically via `CancelSynchronousIo` on stdin + encoder teardown.
3. **Hardened IPC & Local Origin Security** (audited in [docs/analysis/code_review.md](docs/analysis/code_review.md)):
   - **Named Pipe**: Created with `FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE` and a fail-closed current-user SDDL DACL (`D:P(A;;GA;;;OWNER_SID)`). Refuses to start if DACL construction fails.
   - **Secrets Never on CLI**: Server/channel passwords travel strictly over the authenticated Named Pipe; the 256-bit IPC session token is passed via child environment variables (`TS3SB_TOKEN`, `TS3SB_PIPE`), never command-line arguments. Stack password buffers in the plugin are cleared with `SecureZeroMemory`.
   - **Loopback UI Server**: Binds strictly to `127.0.0.1:<ephemeral-port>`, enforces constant-time 256-bit token comparison and strict `Origin` matching on WebSocket upgrades, and `ts3streambridge-viewer.exe` strictly pins `WM_COPYDATA` navigation and `PermissionRequested` callbacks to its initial `http://127.0.0.1:<port>/` origin.
   - **BBCode & Peer Command Sanitization**: All remote strings rendered in TS3 `infoData` or local chat notices strip `[` / `]` / newlines to prevent BBCode injection; `TS3SB1` peer commands validate stream IDs, bound table size, ignore self echoes, and require matching `invokerClientID` ownership on `STOP`.
4. **Hardware-Assisted Media Pipeline**:
   - **Decode (Viewing)**: WebView2 Runtime leverages Chromium's production WebRTC stack with hardware NVDEC/DXVA decoding across VP9, VP8, AV1, and H.264.
   - **Encode (Publishing)**: Single GPU capture (`WGC` with official borderless capture -> `D3D11 VideoProcessor` BGRA->NV12 scaling & aspect-preserving letterboxing) feeds `libvpx VP9` (`profile-id=0`, AVX2 SIMD, zero-lag realtime, screen-content tuned, on-demand keyframes via RTCP PLI/FIR, live bitrate control) as the default codec — matching official TeamSpeak 6 Client's native decoder — with VP8 and Media Foundation NVENC H.264 also available. Audio uses WASAPI System or Windows 11 Process Loopback encoded into 48 kHz stereo 20 ms Opus packets (with 500 ms DTX silence frames when sharing without audio). Pion WebRTC v4 fans out the shared `TrackLocalStaticSample` video and audio tracks to N viewers without re-encoding.

---

## 3. Slot Consumption, On-Demand Lifecycle & Voice Hygiene

- **Fact**: Because the TS3 Plugin SDK cannot multiplex TS6 commands onto the existing TS3 UDP control socket, the companion `teamspeak-go` session occupies **1 temporary server slot only while connected**.
- **Default On-Demand Mode (Zero Idle Slots)**:
  - While idle (or switching channels while idle), **no Companion connection exists** (0 extra server slots).
  - Companion connects automatically when watching a stream, starting a broadcast, or refreshing/opening the panel, and is shared across concurrent watch + publish sessions.
  - When all streaming sessions end and the viewer closes, a debounced atomic idle teardown (`disconnectIfIdle`) disconnects the Companion automatically to release the slot.
  - If the server is at maximum capacity, `ClassifyConnectError` surfaces a clear server-full message without infinite retries.
- **Zero Voice Interference**:
  - `teamspeak-go` never opens audio hardware and never transmits voice packets.
  - Immediately upon connecting, the backend sends `UpdateClient` with `client_input_muted=1`, `client_output_muted=1`, `client_input_hardware=0`, `client_output_hardware=0`, `client_away=1`, `client_away_message="TS3StreamBridge Companion"` so the TS6 server sends zero channel voice UDP traffic to the companion.
- **Clone Limit Safety**: Uses a dedicated persisted P-256 identity (`%APPDATA%\TS3Client\ts3streambridge\identity.key`, auto-upgraded to server PoW security level) so it never triggers `i_client_max_clones_uid` against the user's primary TS3 UID.

---

## 4. Mandatory TS6 Interoperability Constraints

Derived from `teamspeak-go/docs/streams.md`, `teamspeak-js/docs/streams.md`, and live testing against official TeamSpeak 6 servers (`6.0.0-beta15.1`) and official TeamSpeak 6 Client (`6.0.0-beta5.3`):

1. **Capability Check**: Require `STREAM_P2P` in `virtualserver_capability_extensions`.
2. **Native Video Codec (`VP9` Profile 0)**: Official TS6 Client `6.0.0-beta5.3`'s `InternalDecoderFactory` rejects H.264 and natively decodes `VP9` (`profile-id=0`, PT `98`, RTX `99`), `AV1`, and `VP8`. Publisher defaults to `VP9` (`98`, `profile-id=0`, RTX `99`) + `Opus` (`111`).
3. **Unified Plan SDP Structure**:
   - `m=video` (`mid:0`) FIRST, `m=audio` (`mid:1`) SECOND, both strict `a=sendonly`.
   - Mandatory `m=audio` section even when capturing without audio (official TS6 refuses video-only offers).
   - Disable RFC 9335 session-level `a=cryptex` (`RTPHeaderEncryptionPolicyDisable`).
   - Include `a=ice-options:trickle` and `urn:ietf:params:rtp-hdrext:sdes:mid` on both media sections.
   - Register `video/rtx` after `RegisterDefaultInterceptors` so no invalid `a=rtcp-fb` lines attach to RTX payload types.
   - Keep escaped UTF-8 SDP well under TS6's `9,150`-byte command-line limit (VP9+Opus offer is `~1.86 KB`).
4. **Signaling Ordering**: Viewer sends `answer` via `streamsignaling` strictly BEFORE any viewer `iceCandidate` messages; publisher buffers early candidates until `SetRemoteDescription` completes.
5. **External STUN/TURN Provisioning**: TS6 servers supply zero ICE servers. Backend configures default STUN servers (`stun:stun.l.google.com:19302`, `stun:stun1.l.google.com:19302`) plus optional user-configured TURN entries.
6. **Channel Synchronization**: Backend follows TS3 channel switches (moving the companion when `auto_follow_channel` is enabled) and leaves watched streams on channel switch (matching official TS6 client behavior).

---

## 5. Frozen IPC & WebSocket Contract

See [docs/IPC_CONTRACT.md](docs/IPC_CONTRACT.md) for the complete, versioned Named Pipe NDJSON schema (`plugin <-> backend`), `TS3SB1` peer protocol, and authenticated localhost WebSocket schema (`backend <-> viewer`).
