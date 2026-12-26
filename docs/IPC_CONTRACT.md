# TS3StreamBridge IPC & Local WebSocket Contract (v1)

All JSON payloads use UTF-8, `snake_case` keys, and newline-delimited JSON (`\n`) over the Windows Named Pipe.

---

## 1. Plugin DLL <-> Go Backend Named Pipe IPC

### Transport & Security
- **Server**: `ts3streambridge_win64.dll` creates a byte-stream Windows Named Pipe:
  `\\.\pipe\ts3streambridge-ipc-<ts3_pid>-<16hex>`
  with a fail-closed DACL restricted to the current user (`SID` of current process token), `FILE_FLAG_FIRST_PIPE_INSTANCE`, and `PIPE_REJECT_REMOTE_CLIENTS`.
- **Launch Environment Variables** passed to `ts3streambridge-backend.exe` (NEVER on CLI arguments):
  - `TS3SB_PIPE` = full pipe path (`\\.\pipe\ts3streambridge-ipc-<pid>-<nonce>`)
  - `TS3SB_TOKEN` = 64-character hex random session secret (256-bit)
  - `TS3SB_PLUGIN_DIR` = plugin companion directory (where `ts3streambridge-viewer.exe` and `ts3streambridge-capture.exe` reside)
  - `TS3SB_CONFIG_DIR` = TS3 config directory (e.g. `%APPDATA%\TS3Client\ts3streambridge`)
  - `TS3SB_PARENT_PID` = TS3 process ID (backend exits cleanly if parent dies or pipe closes)
- **Authentication**: First message from backend to plugin MUST be `{"type":"auth","token":"<TS3SB_TOKEN>","ui_url":"http://127.0.0.1:<port>","ui_token":"<ui_token>"}`. Plugin rejects and closes the pipe if `token` does not match `TS3SB_TOKEN`.

### Framing
Each line is a single UTF-8 JSON object terminated by `\n` (max line size 1 MiB). Every message has a `"type"` field.

### Plugin -> Backend Messages

1. **`server_connected`**
```json
{
  "type": "server_connected",
  "handler_id": 1,
  "host": "198.51.100.10",
  "port": 9987,
  "server_password": "",
  "server_uid": "abc...",
  "server_name": "Example TS6 Server",
  "server_version": "6.0.0-beta15.1 [Build: 1797521558]",
  "capability_extensions": "FILETIME,STREAM_P2P",
  "stream_p2p": true,
  "self_clid": 1,
  "self_uid": "xyz...",
  "self_nick": "Alice",
  "channel_id": 1,
  "channel_name": "Default Channel",
  "channel_path": "Default Channel",
  "channel_password": "",
  "clients": [
    {"clid": 1, "uid": "xyz...", "nick": "Alice", "channel_id": 1},
    {"clid": 2, "uid": "def...", "nick": "Bob", "channel_id": 1}
  ]
}
```

2. **`server_disconnected`**
```json
{"type": "server_disconnected", "handler_id": 1}
```

3. **`channel_changed`**
```json
{
  "type": "channel_changed",
  "handler_id": 1,
  "channel_id": 2,
  "channel_name": "Gaming",
  "channel_path": "Gaming",
  "channel_password": ""
}
```

4. **`clients_snapshot`**
```json
{
  "type": "clients_snapshot",
  "handler_id": 1,
  "clients": [
    {"clid": 1, "uid": "xyz...", "nick": "Alice", "channel_id": 1}
  ]
}
```

5. **`peer_stream`** (zero-slot TS3↔TS3 discovery relayed from `TS3SB1` `sendPluginCommand`)
```json
{
  "type": "peer_stream",
  "handler_id": 1,
  "active": true,
  "stream_id": "stream-uuid",
  "real_clid": 2,
  "real_uid": "def...",
  "real_nick": "Bob",
  "companion_clid": 15,
  "channel_id": 1,
  "source": "screen",
  "audio": true,
  "name": "Display 1"
}
```

6. **`ui_action`**
```json
{
  "type": "ui_action",
  "action": "open_panel",
  "handler_id": 1,
  "target_clid": 0,
  "target_uid": "",
  "target_nick": "",
  "target_channel_id": 0,
  "value": ""
}
```
Supported `action` values:
- `"open_panel"` — open/focus the TS3StreamBridge Panel window
- `"watch_client"` — watch the active stream belonging to `target_clid` / `target_uid` / `target_nick`
- `"start_stream"` — open the Share Screen modal in the panel
- `"stop_stream"` — stop any currently published stream
- `"open_settings"` — open the Advanced Settings modal in the panel
- `"refresh_streams"` — connect Companion on-demand (if idle) and rescan active streams
- `"set_local_notifications"` — toggle local TS3 stream start/stop notifications (`value`: `"on"` / `"off"`)

7. **`shutdown`**
```json
{"type": "shutdown"}
```

### Backend -> Plugin Messages

1. **`auth`** (first message after pipe connect)
```json
{
  "type": "auth",
  "token": "<TS3SB_TOKEN>",
  "ui_url": "http://127.0.0.1:54321",
  "ui_token": "<ui_token>"
}
```

2. **`state_update`**
```json
{
  "type": "state_update",
  "handler_id": 1,
  "companion_connected": true,
  "companion_clid": 5,
  "companion_nick": "Alice [Stream]",
  "connection_mode": "on_demand",
  "local_stream_notifications": true,
  "stream_p2p": true,
  "publishing_stream_id": "",
  "watching_stream_ids": ["stream-uuid"],
  "active_streams": [
    {
      "id": "stream-uuid",
      "clid": 2,
      "owner_uid": "def...",
      "owner_nick": "Bob",
      "real_clid": 2,
      "real_uid": "def...",
      "real_nick": "Bob",
      "channel_id": 1,
      "name": "Screen 1",
      "source": "screen",
      "audio": true,
      "viewers": 1,
      "watching": false,
      "is_self": false,
      "via_peer": false
    }
  ],
  "error": "",
  "error_kind": ""
}
```

3. **`notify_user`**
```json
{
  "type": "notify_user",
  "handler_id": 1,
  "level": "info",
  "message": "Bob started streaming: Screen 1"
}
```

---

## 2. TS3↔TS3 Peer Discovery Wire Format (`sendPluginCommand`)

Exchanged strictly between TS3StreamBridge peers using TS3 API 26 `sendPluginCommand` (zero extra server slots):
- `TS3SB1|LIVE|<stream_id>|<companion_clid>|<channel_id>|<audio:0|1>|<source>|<sanitized_name>`
- `TS3SB1|STOP|<stream_id>`
- `TS3SB1|SYNC` (sent once on connect to a `STREAM_P2P` server so active peers reply directly via `PluginCommandTarget_CLIENT`)

---

## 3. Capture Worker Binary Framing (`ts3streambridge-capture.exe` stdout)

20-byte little-endian header followed by `payload_len` bytes:
- `[0..3]` Magic: `T3SB`
- `[4]` Kind: `1` = H.264 Annex-B, `2` = Opus 48 kHz stereo (20 ms), `3` = Telemetry JSON, `4` = VP9, `5` = VP8
- `[5]` Flags: `0x01` = keyframe, `0x02` = hardware-encoded
- `[6..7]` Reserved (`0`)
- `[8..15]` `timestamp_us` (`uint64` monotonic microseconds)
- `[16..19]` `payload_len` (`uint32`)

---

## 4. Backend <-> WebView2 Viewer Local HTTP + WebSocket Protocol

- Bound strictly to `127.0.0.1:<ephemeral-port>`.
- HTTP serves embedded UI at `GET /?token=<ui_token>&mode=<panel|watch|start|settings>&stream_id=<id>`.
- WebSocket endpoint: `ws://127.0.0.1:<port>/ws?token=<ui_token>` (rejects missing/invalid token or non-loopback `Origin`).

### UI -> Backend WS Messages
- `{"type":"get_state"}`
- `{"type":"refresh_streams"}`
- `{"type":"watch","stream_id":"<id>","message":""}`
- `{"type":"watch_answer","stream_id":"<id>","sdp":"v=0..."}`
- `{"type":"watch_candidate","stream_id":"<id>","candidate":"candidate:...","sdp_mid":"0","sdp_mline_index":0}`
- `{"type":"watch_leave","stream_id":"<id>"}`
- `{"type":"update_settings","settings":{"config_version":2,"connection_mode":"on_demand","borderless_capture":true,"auto_follow_channel":true,"auto_accept_viewers":true,"local_stream_notifications":true,"stun_servers":["stun:stun.l.google.com:19302"],"turn_servers":[],"nickname_suffix":" [Stream]"}}`
- `{"type":"connect_companion"}` / `{"type":"disconnect_companion"}`
- `{"type":"list_sources"}`
- `{"type":"start_publish","name":"...","source":"screen","source_id":"...","audio_mode":"none|system|app","audio_pid":0,"width":1920,"height":1080,"fps":60,"bitrate_kbps":6000,"hw_encode":true,"borderless":true}`
- `{"type":"stop_publish"}`
- `{"type":"set_bitrate","bitrate_kbps":6000}`

### Backend -> UI WS Messages
- `{"type":"state","state":{...},"settings":{...},"ice_servers":[{"urls":["stun:stun.l.google.com:19302"]}],"publish_status":{...},"server_name":"...","server_addr":"...","server_connected":true}`
- `{"type":"watch_offer","stream_id":"<id>","stream":{...},"sdp":"v=0..."}`
- `{"type":"watch_candidate","stream_id":"<id>","candidate":"candidate:...","sdp_mid":"0","sdp_mline_index":0}`
- `{"type":"watch_closed","stream_id":"<id>","cause":"stopped|left|closed|disconnected","reason":0}`
- `{"type":"watch_error","stream_id":"<id>","error":"..."}`
- `{"type":"sources","sources":{...},"ready":true}`
- `{"type":"publish_status","status":{...}}`
- `{"type":"command","action":"open_panel|watch|start_stream|settings","stream_id":"<id>"}`
- `{"type":"toast","level":"info|warn|error","message":"..."}`
