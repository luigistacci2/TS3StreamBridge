# TS3StreamBridge v0.2.0-alpha.2 — TS3 Audio Echo Fix

> **Pre-release (Alpha):** Fixes voice echo / double audio when watching TS3 ↔ TS3 (and TS3 → TS6) screen shares by automatically excluding TeamSpeak 3's own audio from system loopback capture.

## What's Fixed

- **TeamSpeak 3 Audio Filtering (No More Double Voice)**:
  - System Audio screen sharing now uses Windows 10 (20348+) / Windows 11 WASAPI Process Loopback (`PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE`) anchored to TeamSpeak 3's process tree (`TS3SB_PARENT_PID` → `--exclude-pid`).
  - Automatically filters out **TeamSpeak 3 voice chat, soundpacks, and TS3StreamBridge viewer/WebView2 audio**, while keeping games, browsers, music, and all other desktop audio crisp and clear.
  - Gracefully falls back to standard system loopback on older Windows 10 builds (< 20348).
- **Per-Window Audio Safety**:
  - Sharing the TeamSpeak 3 window itself, the TS3StreamBridge viewer window, or an ancestor window (such as `explorer.exe`) in *Selected Window Audio* mode now suppresses audio instead of looping voice back into the channel, with process creation-time verification against Windows PID reuse.
  - Failed per-window audio capture no longer leaks full desktop audio.
- **Audio Engine Stability & Sync**:
  - High-resolution waitable timer pacing (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) and clean partial-PCM flushing prevent clicks/pops and RTP clock drift during quiet periods.
  - Added MMCSS `"Pro Audio"` capture thread priority, stop-aware WASAPI activation, and automatic recovery when switching or unplugging headsets (`AUDCLNT_E_DEVICE_INVALIDATED`).

## Download & Installation

1. Download **`ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin`** and **`SHA256SUMS.txt`** from the assets below.
2. *(Optional)* Verify the file checksum:
   ```powershell
   Get-FileHash .\ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin -Algorithm SHA256
   ```
3. Close TeamSpeak 3 (if running), double-click `ts3streambridge-0.2.0-alpha.2-win64.ts3_plugin` to install via the official TeamSpeak 3 Package Installer, and restart TeamSpeak 3.

## System Requirements

- Windows 10 (Build 20348+) or Windows 11 x64 (required for TS3 audio process-tree exclusion and per-application loopback)
- TeamSpeak 3 Client x64 (`3.6.x`, Plugin API 26)
- Microsoft Edge WebView2 Runtime x64 (pre-installed on Windows 11)
- A TeamSpeak 6 server advertising `STREAM_P2P` (no server-side add-on required)
