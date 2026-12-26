# Security Policy

## Supported Versions

TS3StreamBridge is currently in **alpha** (`v0.2.0-alpha.1`). Security fixes are applied to the latest `main` branch and released in the next pre-release/release build.

| Version | Supported |
| :--- | :--- |
| `0.2.x-alpha` | Yes |
| `< 0.2.0` | No |

## Reporting a Vulnerability

Please **do not** open a public GitHub Issue for security vulnerabilities.

Instead, report vulnerabilities privately via **GitHub Security Advisories** (*Security → Advisories → Report a vulnerability* on this repository).

Please include:
- A clear description of the vulnerability and affected component (`plugin/`, `backend/`, `viewer/`, `capture/`, or packaging)
- Steps to reproduce or a minimal proof of concept
- Affected OS, TeamSpeak 3 version, and TS3StreamBridge version

We aim to acknowledge reports within 72 hours and coordinate a fix before public disclosure.

## Security & Privacy Architecture Notes

Users and contributors should be aware of the following design properties:

1. **WebRTC Peer-to-Peer IP Visibility**: TeamSpeak 6 `STREAM_P2P` establishes direct WebRTC peer-to-peer connections between streamer and viewers. Unless you configure a TURN relay server and relay-only ICE routing, your public IP address is visible to stream participants during ICE connectivity checks — the same behavior as official TeamSpeak 6 P2P streaming.
2. **Local IPC Hardening**:
   - The Windows Named Pipe (`\\.\pipe\ts3streambridge-ipc-<pid>-<hex>`) uses a fail-closed current-user SID DACL, `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`, and a 256-bit random session token passed strictly via child environment variables (`TS3SB_TOKEN`).
   - Server and channel passwords are never passed on process command lines and stack buffers in the plugin DLL are cleared with `SecureZeroMemory`.
   - The local HTTP/WebSocket bridge binds exclusively to `127.0.0.1:<ephemeral-port>`, validates a constant-time 256-bit token and strict loopback `Origin`, and `ts3streambridge-viewer.exe` pins `WM_COPYDATA` navigation and WebView2 permission requests to its initial loopback origin.
3. **Untrusted Remote Input**:
   - Stream titles and nicknames displayed in TeamSpeak 3 `infoData` and local chat notifications strip BBCode brackets (`[`, `]`) and control characters to prevent BBCode injection.
   - `TS3SB1` peer discovery commands validate stream IDs, enforce per-sender ownership on `STOP`, ignore self echoes, and bound in-memory state.
4. **Local Secrets**:
   - Your Companion identity private key (`%APPDATA%\TS3Client\ts3streambridge\identity.key`) and settings (`config.json`) stay strictly on your local machine and are never transmitted except for standard TeamSpeak public-key handshake proof. Never share `identity.key` or `backend.log` with untrusted parties.
