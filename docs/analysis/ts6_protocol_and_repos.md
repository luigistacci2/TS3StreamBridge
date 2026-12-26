# TeamSpeak 6 Native Streaming Protocol & Library Analysis Report

*Scope: Read-only factual analysis of `teamspeak-go`, `teamspeak-js`, `teamspeak6-server`, and `pion-webrtc` for designing a TeamSpeak 3 plugin interoperable with official TeamSpeak 6 clients and TeamSpeak 6 Server `6.0.0-beta15.1`.*

---

## 1. Repository Overview: Versions, Licenses, Languages, and Dependencies

| Repository | Version / Git Ref | License | Language / Runtime | Core Dependencies |
| --- | --- | --- | --- | --- |
| **teamspeak-go** | `v1.0.0-beta.29` (`63c0e44`) | MIT (`refs/teamspeak-go/LICENSE`) | Go `1.26.0` (supports Go 1.26 & 1.27; pure Go, **zero CGO**) | Module `github.com/honeybbq/teamspeak-go` (`refs/teamspeak-go/go.mod#L1-L11`):<br>• `github.com/oasisprotocol/curve25519-voi` (`v0.0.0-20261124131029-91a58be5f96f`)<br>• `github.com/tink-crypto/tink-go/v2` (`v2.9.0`)<br>• `golang.org/x/crypto` (`v0.62.0`)<br>• Indirect: `golang.org/x/sys` (`v0.51.0`)<br>Separate e2e submodule (`refs/teamspeak-go/stream/e2e/go.mod#L1-L36`) adds `github.com/pion/webrtc/v4` (`v4.2.30`). |
| **teamspeak-js** | `1.0.0-beta.34` (`1509099`) | MIT (`refs/teamspeak-js/LICENSE`) | TypeScript (ESM, Node.js `>=22.12`, TS `5.2+` published types) | Package `@honeybbq/teamspeak` (`refs/teamspeak-js/package.json#L1-L209`):<br>• Direct: `@noble/curves` (`^2.4.0`)<br>• Optional peer: `ssh2` (`^1.17.0`)<br>• `@honeybbq/teamspeak/stream` has zero `node:*` imports, zero `Buffer`, and zero WebRTC deps (live WebRTC test uses `werift` as test-seam dev dep). |
| **teamspeak6-server** | `v6.0.0-beta15.1` / `v6.0.0-beta15` (`315d9cd`) | Proprietary TeamSpeak GTC & Privacy Policy (`refs/teamspeak6-server/LICENSE.md`) | Docs / Docker Compose only (no server source code in repo) | Docker image `teamspeaksystems/teamspeak6-server:latest`; SQLite3 or MariaDB backend (`refs/teamspeak6-server/compose/example-compose-sqlite.yaml`). |
| **pion-webrtc** | `v4` (`main` @ `3dff254`; `teamspeak-go/stream/e2e` pins `v4.2.30`) | MIT (`refs/pion-webrtc/LICENSE`) | Go `1.24.0` (pure Go, **zero CGO**) | Module `github.com/pion/webrtc/v4` (`refs/pion-webrtc/go.mod#L1-L35`):<br>• `pion/datachannel v1.6.4`, `pion/dtls/v3 v3.1.16`, `pion/ice/v4 v4.4.10`, `pion/interceptor v0.1.53`, `pion/logging v0.2.4`, `pion/randutil v0.1.0`, `pion/rtcp v1.2.21`, `pion/rtp v1.10.6`, `pion/sctp v1.12.3`, `pion/sdp/v3 v3.0.20`, `pion/srtp/v3 v3.1.3`, `pion/stun/v4 v4.0.1`, `pion/transport/v5 v5.1.7`, `pion/turn/v5 v5.1.5`, `golang.org/x/net v0.50.0` (plus test-only `agouti`, `testify`). |

---

## 2. Exact TeamSpeak 6 Streaming Protocol

### 2.1 Connection Handshake, Versions, UIDs, and Identity Security Level

1. **UDP `Init1` & RSA Puzzle (`clientinitiv`)**
   - Implemented in `refs/teamspeak-go/internal/handshake/crypt_handshake.go#L22-L204` (`StartInit1`, `ProcessInit1`).
   - Every `Init1` packet starts with `InitVersion = 1566914096` (`3.5.0 [Stable]`, L23).
   - Steps `0x00` → `0x03` perform the cookie/timestamp handshake; step `0x03` delivers an RSA squaring puzzle (`IsPuzzleStep`, L140-142), solved by `tc.SolveRsaChallenge` (`buildInit1Step4Packet`, L144-184).
   - Step `0x04` (`clientInitIV`, L188-204) appends the `clientinitiv` command with 10 random `alpha` bytes and the P-256 public key:
     ```
     clientinitiv alpha=<base64(10B)> omega=<pubKeyBase64> ot=1 ip=
     ```

2. **Key Exchange (`initivexpand2` / `clientek` or Legacy `clientinitiv`)**
   - **Modern path (TS3/TS6)**: Server responds with `initivexpand2` (`l`, `omega`, `proof`, `beta`), handled by `(*Client).handleHandshakeExpand2` (`refs/teamspeak-go/client/handshake.go#L49-L76`).
   - Client generates an ephemeral Curve25519 key pair (`crypto.GenerateTemporaryKey`), signs `publicKey[0:32] || beta[0:54]` (86 bytes) with the identity's P-256 private key (`buildClientEkProof`, L99-L116), and sends `clientek` under the public dummy key (`sendClientEkPacket`, L78-L97):
     ```
     clientek ek=<base64(32B)> proof=<base64(sig)>
     ```
   - `handshake.CryptoInit2` (`refs/teamspeak-go/internal/handshake/crypt_init2.go#L23-L53`) verifies the server's `proof` over `license` with `omega`, parses the license chain (`ParseLicenses` → `DeriveKey`), runs Ed25519/X25519 ECDH (`GetSharedSecret2`), and activates the session shared secret (`SetSharedSecret`).
   - **Legacy P-256 path**: Handled by `(*Client).handleHandshakeInitIV` (`refs/teamspeak-go/client/handshake.go#L25-L44`) upon server `clientinitiv` (`alpha`, `beta`, `omega`).

3. **`clientinit` & `versions.ClientVersion`**
   - Sent immediately after key derivation by `(*Client).sendClientInit` / `buildClientInitCommand` (`refs/teamspeak-go/client/handshake.go#L211-L243`) with 14 ordered parameters:
     `client_nickname`, `client_version`, `client_platform`, `client_input_hardware=1`, `client_output_hardware=1`, `client_default_channel`, `client_default_channel_password`, `client_server_password`, `client_meta_data`, `client_version_sign`, `client_key_offset`, `client_nickname_phonetic`, `client_default_token`, `hwid` (`base64(SHA1(pubKeyBase64))`).
   - Server and channel passwords are hashed as `base64(SHA1(password))` (`prepareClientPassword`, `refs/teamspeak-go/client/handshake.go#L275-L287`).
   - **Client version & signature**: `versions.ClientVersion` (`refs/teamspeak-go/versions/versions.go#L18-L25`) carries `{Platform, Version, Sign}` (64-byte Ed25519 signature over `Platform` + `Version`).
     - Default version in both SDKs is `Windows_3_X_X_5680278000` (`Platform: "Windows"`, `Version: "3.?.? [Build: 5680278000]"`, `refs/teamspeak-go/client/handshake.go#L247-L251`, `refs/teamspeak-go/versions/versions.go#L10739-L10743`). Its build timestamp (`5680278000`) exceeds TS6's default `virtualserver_min_client_version=1560850141` (`refs/teamspeak-go/client/testdata/view/server-ts6.txt#L4`).
     - A TS6 client entry also exists: `Windows_6_0_0_beta2_1737468425` (`Version: "6.0.0-beta2 [Build: 1737468425]"`, `refs/teamspeak-go/versions/versions.go#L10732-L10736`).

4. **Server Completion (`initserver`) & TS6 UID SHA-256 vs SHA-1**
   - `(*Client).handleInitServer` (`refs/teamspeak-go/client/handshake.go#L126-L185`) validates `aclid` (assigned client ID), parses `ServerCapabilities` (`refs/teamspeak-go/client/capabilities.go#L38-L63`), and selects the UID hash algorithm from `virtualserver_version`:
     - `UIDAlgorithmForVersion` (`refs/teamspeak-go/capabilities.go#L27-L34`): major version `< 6` → `UIDSHA1` (TS3, 20 bytes); major `>= 6` → `UIDSHA256` (TS6, 32 bytes).
     - `identity.UID(publicKey, algorithm)` (`refs/teamspeak-go/identity/identity.go#L342-L354`): computes `base64(SHA256([]byte(publicKeyBase64)))` on TS6 vs `base64(SHA1([]byte(publicKeyBase64)))` on TS3.
     - Note: `hwid` in `clientinit` still uses SHA-1 (`refs/teamspeak-go/client/handshake.go#L219-L221`).

5. **Identity Security Level**
   - An `identity.Identity` (`refs/teamspeak-go/identity/identity.go#L72-L76`) is an ECDSA P-256 keypair (`encodePublicKey` encodes ASN.1 DER bitstring + 32B `X` + 32B `Y`, base64-encoded, L204-L237) plus a `uint64` `offset`.
   - `SecurityLevel()` (L253-L263) hashes `publicKeyBase64 || decimal(offset)` with SHA-1 and counts trailing zero bits starting from bit 0 of byte 0 (`countTrailingZeros`, L304-L321; `MaxSecurityLevel = 160`).
   - `Generate(ctx, level)` / `UpgradeToLevel(ctx, level)` (L82-L93, L270-L295) increments `offset` until reaching `level`. Default TS6 server requires `virtualserver_needed_identity_security_level=8` (`refs/teamspeak-go/client/testdata/view/server-ts6.txt#L4`).

---

### 2.2 Slot Consumption, Voice Interference, and UX Mitigation

| Aspect | Factual Behavior from Codebase |
| --- | --- |
| **Server Slot Consumption** | **Yes.** A secondary `teamspeak-go` `client.Client` establishes a full UDP voice client session (`client_type=0`), receives a server-assigned `aclid`, increments `virtualserver_clientsonline`, and **occupies 1 regular slot** out of `virtualserver_maxclients` (32 on TS6 beta license; `refs/teamspeak6-server/README.md#L21`). |
| **Clone Limit (`i_client_max_clones_uid`)** | Connecting a second client with the **same identity** can be rejected with error `521` (`0x0209`, `errcode.ClientTooManyClonesConnected`, `refs/teamspeak-go/errcode/errcode.go#L68-L69`) if restricted by `i_client_max_clones_uid` (`refs/teamspeak-go/perm/perm.go#L538-L540`). Using a dedicated companion identity avoids UID clone limits (though it still uses 1 slot and inherits guest/default permissions unless assigned a group). |
| **Outgoing Voice** | **Never sent unless explicitly called.** Voice/whisper packets are only transmitted when the application invokes `SendVoice`, `SendWhisper`, or `SendGroupWhisper` (`refs/teamspeak-go/client/api.go#L40-L231`). |
| **Incoming Voice** | **Dropped locally by default, BUT still forwarded by the server unless muted.** In `(*Client).handleVoicePacket` (`refs/teamspeak-go/client/commands.go#L907-L929`), if no `VoiceReceiver` was registered via `NewVoiceReceiver`, incoming voice/whisper packets return immediately (`if !c.hasVoiceReceivers() { return }`). However, because `buildClientInitCommand` sends `client_input_hardware=1` and `client_output_hardware=1` (`refs/teamspeak-go/client/handshake.go#L229-L230`), the server **will still send channel voice UDP packets** to the companion client until the client updates its mute/hardware flags. |
| **Stopping Server-Side Voice Forwarding** | Call `UpdateClient` (`clientupdate`, `refs/teamspeak-go/api_clients.go#L238-L287`) right after connecting with `IsInputMuted=true`, `IsOutputMuted=true`, `HasInputHardware=false`, `HasOutputHardware=false`, and `IsAway=true` (+ optional `AwayMessage`). As documented and measured on TS3 & TS6 (`refs/teamspeak-go/api_clients.go#L239-L255`, `refs/teamspeak-go/client/api.go#L33-L38`), setting `client_output_muted=1` or `client_output_hardware=0` causes the server to send **no voice or whispers** to this client. |
| **Minimizing Slot / UX Impact** | 1. **On-demand connect** (connect companion only when user clicks Watch or Start Stream, disconnect immediately after) avoids occupying a slot while idle—critical on 32-slot TS6 beta servers.<br>2. **Trade-off for discovery**: Stream discovery relies on `notifystreamstarted` (sent only to clients in the publisher's channel) and `client_is_streaming` (`requeststreaminfo`), which requires a TS6-aware client to observe channel state. If the primary TS3 client cannot see TS6 stream notifications/properties, either a persistent muted/away companion (or periodic/channel-switch probe) is needed for discovery.<br>3. **UX conventions**: Use `UpdateClient` to set `IsOutputMuted=true`, `IsInputMuted=true`, `IsAway=true`, `AwayMessage="Stream Companion"`, a clear nickname convention (e.g., `<User> [Stream]`), and `WithMetaData(...)` so other instances of the plugin can recognize companion clients.<br>4. **Channel following**: `notifystreamstarted` is channel-scoped (`refs/teamspeak-go/stream/live_streams_test.go#L109-L141`); `SubscribeChannel` / `SubscribeAllChannels` (`refs/teamspeak-go/client/api_voice.go#L75-L107`) brings `client_is_streaming` into view without joining channels (and without bringing voice). However, to **publish** a stream visible in the user's channel via `notifystreamstarted`, the companion must be in that channel (`MoveClient` / `WithDefaultChannel`). |

---

### 2.3 Complete Stream Lifecycle (Wire Commands, Notifications & Error Codes)

#### Capability Gate
- Streams require `STREAM_P2P` (`teamspeak.ServerExtensionStreamP2P`, `refs/teamspeak-go/status.go#L73`) in `initserver`'s `virtualserver_capability_extensions` (e.g., `FILETIME,STREAM_P2P` in `refs/teamspeak-go/client/testdata/view/server-ts6.txt#L3`).
- Checked via `(*Streams).Supported()` (`refs/teamspeak-go/stream/streams.go#L276-L278`); without it, `Publish` and `Watch` fail immediately with `*stream.UnsupportedError` without transmitting anything (TS3 servers silently ignore stream commands).

#### Stream Wire Commands & Notifications (`refs/teamspeak-go/stream/wire.go#L17-L53`)

| Direction | Name | Exact Wire Parameters / Behavior |
| --- | --- | --- |
| **C → S** | `setupstream` | `name=<str> type=<0..4> bitrate=<0..2147483647> accessibility=<0..3> mode=1 viewer_limit=<0..65535> audio=<0\|1>` (`refs/teamspeak-go/stream/wire.go#L88-L102`). **All 7 parameters are mandatory** (server refuses if any omitted). `mode=1` (`TransportP2P`) is the only mode accepted for ordinary clients. Correlated via `return_code` on `notifystreamstarted` (`specSetupStream`, L55-L57). |
| **S → C** | `notifystreamstarted` | Sent to all clients in publisher's channel (including publisher). Carries `id`, `clid`, `name`, `type`, `bitrate` *(server-substituted, not requested value)*, `accessibility` or `access`, `mode`, `viewer_limit`, `audio`. **Only the publisher's copy echoes `return_code`** (`refs/teamspeak-go/stream/live_streams_test.go#L867-L889`). |
| **C → S** | `requeststreaminfo` | `clid=<clientID>` (`refs/teamspeak-go/stream/wire.go#L140-L142`). Triggered once per client in view whose `client_is_streaming=1` (`prop.ClientIsStreaming`, `onClientEnter` / `onClientUpdated` / `rescan`, `refs/teamspeak-go/stream/session.go#L350-L435`). |
| **S → C** | `notifystreaminfo` | One row per active stream of `clid` (or an empty row without `id` if not streaming). Carries `id`, `clid`, `name`, `type`, `bitrate`, `access`/`accessibility`, `mode`, `viewer_limit`, `audio`, and `viewer` *(count including pending requests, only present here)*. Echoes `return_code` (`refs/teamspeak-go/stream/wire.go#L371-L413`, `refs/teamspeak-js/test/seam/live/stream/streams.integration.test.ts#L931-L947`). |
| **C → S** | `joinstreamrequest` | `id=<streamID> clid=<streamerCLID> msg=<str> is_remove=<0\|1>` (`refs/teamspeak-go/stream/wire.go#L105-L112`). `is_remove=0` asks to watch; `is_remove=1` withdraws a pending request or leaves a watched stream. |
| **S → C** | `notifyjoinstreamrequest` | Relayed to stream owner **from any channel** (server does **not** enforce `viewer_limit` or `accessibility`). Carries `id`, `clid` (viewer), `msg`, and `is_remove=1` on withdrawal/leave (`refs/teamspeak-go/stream/session.go#L494-L505`). If viewer is out of publisher's view, SDK resolves UID/nickname via `clientgetuidfromclid` (`refs/teamspeak-go/stream/publish.go#L495-L505`). |
| **C → S** | `respondjoinstreamrequest` | `id=<streamID> clid=<viewerCLID> msg=<str> offer=<SDP\|""> decision=<1\|0>` (`refs/teamspeak-go/stream/wire.go#L116-L124`). **Empty `offer=` must still be sent on deny (`decision=0`)**, otherwise server returns error `1542`. Server remembers no denial (`Options.RememberDenied` enforces an in-memory 1024-UID LRU client-side). |
| **S → C** | `notifyrespondjoinstreamrequest` | Relayed to requesting viewer: `id`, `decision` (`"1"` accept / `"0"` deny), `msg`, `offer` (publisher's SDP offer on accept; `refs/teamspeak-go/stream/session.go#L774-L804`). |
| **C → S** | `streamsignaling` | `id=<streamID> clid=<peerCLID> json=<JSON>` (`refs/teamspeak-go/stream/wire.go#L128-L134`). Relays WebRTC answer, ICE candidates, renegotiation offers, or arbitrary JSON between publisher and accepted viewer. |
| **S → C** | `notifystreamsignaling` | `id=<streamID> clid=<peerCLID> json=<JSON>` (`refs/teamspeak-go/stream/session.go#L521-L547`). Relayed verbatim and in order; messages arriving before `notifyrespondjoinstreamrequest` completes are buffered up to `maxKept = 256`. |
| **S → C** | `notifystreamclientjoined` | `id=<streamID> clid=<viewerCLID>`. Sent to publisher, other participants, and idle clients in publisher's channel (`refs/teamspeak-js/src/stream/wire.ts#L78`). |
| **S → C** | `notifystreamclientleft` | `id=<streamID> clid=<viewerCLID>`. Sent to publisher and accepted viewers (including the leaving viewer) when a viewer leaves or disconnects (`refs/teamspeak-go/stream/session.go#L507-L519`). |
| **C → S** | `stopstream` | `id=<streamID> reason=<uint32>` (`refs/teamspeak-go/stream/wire.go#L136-L138`). Note: server does **not** restrict who may call `stopstream`; anyone can stop any stream ID. |
| **S → C** | `notifystreamstopped` | `id=<streamID> reason=<uint32>`. Sent to publisher's channel and stream participants, **not** to the client that sent `stopstream`. Publisher disconnect reports `reason=1` (`refs/teamspeak-go/stream/types.go#L350-L353`, `refs/teamspeak-go/stream/live_streams_test.go#L596-L598`). |

#### Enum Wire Values (`refs/teamspeak-go/stream/types.go#L22-L120`)
- **`type` (`Source`)**: `0`=none, `1`=camera, `2`=screen (default), `3`=window, `4`=session.
- **`accessibility` (`Accessibility`)**: `0`=none, `1`=public (default), `2`=contacts, `3`=private.
- **`mode` (`Transport`)**: `1`=p2p (`TransportP2P`). Any other reported mode causes `Watch` to fail with `*TransportUnsupportedError` before sending.
- **`client_is_streaming` expiry**: When `client_is_streaming` clears to `0` (or client enters view with `0`), both SDKs wait a `goneGrace = 2s` timer before ending known streams with `EndCauseGone`—allowing a concurrent `notifystreamstopped` (with its real `reason`) to win (`refs/teamspeak-go/stream/session.go#L305-L343`).
- **No viewer kick**: The TS6 server has **no command for a publisher to evict a single viewer**; closing a `ViewerPeer` ends only the publisher's side (the viewer stays a participant on the server until it leaves or the publisher calls `stopstream`; `refs/teamspeak-go/stream/peer.go#L169-L176`).

#### Stream Error Codes (`refs/teamspeak-go/errcode/errcode.go#L435-L448`)
| Decimal | Hex | Constant | Meaning |
| --- | --- | --- | --- |
| `5635` | `0x1603` | `StreamNotFound` | Stream does not exist / ended (also returned to hide stream from non-participants). |
| `5636` | `0x1604` | `StreamNotParticipating` | Signalling attempted by non-participant (only owner ↔ accepted viewer allowed). |
| `5638` | `0x1606` | `StreamAlreadyJoined` | Viewer already has a pending or accepted join request for this stream. |
| `5639` | `0x1607` | `StreamJoinRequestRedacted` | Join request was already answered or never existed. |

---

### 2.4 ICE / STUN / TURN Provisioning

**Finding: TeamSpeak 6 Server does NOT provide any ICE, STUN, or TURN servers or credentials.**

Verified across all four repositories:
1. **TS6 `initserver` capture** (`refs/teamspeak-go/client/testdata/view/server-ts6.txt#L3`) contains zero ICE/STUN/TURN fields—only `virtualserver_capability_extensions=FILETIME,STREAM_P2P`.
2. **TS6 `servergetvariables` (`notifyserverupdated`) capture** (`refs/teamspeak-go/client/testdata/view/server-ts6.txt#L4`) contains only `virtualserver_sfu_endpoint` (empty on self-hosted TS6 servers; `refs/teamspeak-go/prop/prop.go#L371-L373`, `refs/teamspeak-js/src/core/property-name.ts#L235-L236`) and zero STUN/TURN keys.
3. **Stream notifications** (`notifystreamstarted`, `notifystreaminfo`, `notifyrespondjoinstreamrequest`, `notifystreamsignaling`) carry no ICE server lists or TURN credentials (`refs/teamspeak-go/stream/wire.go#L371-L413`, `refs/teamspeak-js/src/stream/wire.ts#L387-L416`).
4. **`teamspeak6-server/CONFIG.md`** has no ICE, STUN, TURN, or SFU configuration options.
5. **SDK usage**: Both `teamspeak-go/stream/e2e/e2e_test.go` (L121, L215) and `teamspeak-js/examples/stream-watch.ts` (L64) pass empty `iceServers` for loopback/LAN tests, while `teamspeak-js/docs/streams.md` (L34-L36) explicitly configures an external STUN server (`stun:stun.l.google.com:19302`).

**Implication for the TS3 plugin:** For Internet peers behind NAT/firewalls, the plugin must configure its own STUN servers (and optionally user/admin-provided TURN servers for symmetric NAT fallback) in `webrtc.Configuration.ICEServers`.

---

### 2.5 Exact WebRTC Interop Constraints with Official TS6 Client

Documented from manual interop testing against **TS6 Client `6.0.0-beta5` (macOS)** on **TS6 Server `6.0.0-beta13.1`** (`refs/teamspeak-go/docs/streams.md#L166-L195`, `refs/teamspeak-js/docs/streams.md#L170-L202`):

1. **Mandatory `m=audio` Section in Offers**
   - When publishing, the official TS6 client **only answers an SDP offer that contains an `m=audio` section** (`(?m)^m=audio[ \t]`, `hasAudioSection`, `refs/teamspeak-go/stream/wire.go#L415-L420`).
   - For a video-only offer, TS6 client never sends an `answer`, displays a fallback picture, and keeps the "Join" button visible—clicking it then fails silently because the server already counts the viewer as joined.
   - **Required workaround**: Always add a `sendonly` audio transceiver (`pc.AddTransceiverFromKind(webrtc.RTPCodecTypeAudio, webrtc.RTPTransceiverInit{Direction: webrtc.RTPTransceiverDirectionSendonly})`) even when sharing video without audio (`refs/teamspeak-go/stream/e2e/e2e_test.go#L126-L130`). Placing `m=audio` before `m=video` is accepted.
   - Both SDKs emit warning `WarningOfferWithoutAudio` (`"offer-without-audio"`) via `Streams.OnWarning` if `Accept` or `SendOffer` is called without `m=audio`, while still sending the offer unchanged.

2. **Strict Command-Line / SDP Size Limit (~9.2 KB)**
   - TS6 server **silently drops** any command line longer than **9,203 bytes** (escaped UTF-8, including ` return_code=N`): measured on `6.0.0-beta13.1`, a 9,203-byte line passed and 9,204 bytes was dropped with no error response (`refs/teamspeak-go/stream/wire.go#L59-L70`).
   - Both SDKs enforce `maxCommandLineBytes = 9150` bytes before ` return_code=N` (up to 23 extra bytes) via `assertFits` (`refs/teamspeak-go/stream/wire.go#L152-L158`), returning `*PayloadTooLargeError` **without consuming a pending `JoinRequest`** so the publisher can shorten the SDP and retry (`refs/teamspeak-go/stream/publish.go#L424-L429`).
   - Observed SDP sizes:
     - Official TS6 client offers (1 video + 1 audio): **~3.9 KB**.
     - Browser full-codec offers: **~6.0 KB** (audio+video), **~4.8 KB** (video-only).
     - Pion default-codec offer (1 VP8 track + 1 audio transceiver): **~5.6 KB**.
   - **Recommendation**: Trim codecs via custom `MediaEngine` or `RTPTransceiver.SetCodecPreferences` (e.g., Opus + H.264/VP8/AV1) and use trickle ICE (send candidates via `streamsignaling` rather than embedding all candidates into the offer) to stay well below 9,150 bytes (remembering TS command escaping expands `\r`, `\n`, spaces, `/`, `|` into 2-byte escape sequences!).

3. **Exact JSON Wire Format for `streamsignaling`** (`refs/teamspeak-go/stream/wire.go#L162-L267`)
   - HTML characters (`<`, `>`, `&`) are **not** escaped (`enc.SetEscapeHTML(false)`), and key order is preserved:
     - **Answer (viewer → publisher):**
       ```json
       {"cmd":"answer","args":{"answer":"v=0\r\n..."}}
       ```
     - **ICE candidate (both directions):**
       ```json
       {"cmd":"iceCandidate","args":{"sdp":"candidate:1 1 udp ...","mid":"0","mLine":0}}
       ```
       (`mid` is string or `null`; `mLine` is `uint16` or `null`).
     - **Renegotiation offer (publisher → viewer):**
       ```json
       {"cmd":"offer","args":{"offer":"v=0\r\n..."}}
       ```
       (`parseSignal` defensively accepts `cmd` = `"offer"` or `"reconnectOffer"` and `args` as raw string, `{"offer":"..."}`, or `{"sdp":"..."}`, L236-L246).
   - **Ordering requirement**: Viewer must send `view.Answer(...)` **before** sending its ICE candidates, otherwise candidates can outrun the answer before the publisher calls `SetRemoteDescription` (`refs/teamspeak-go/stream/e2e/e2e_test.go#L233-L270`).

4. **Codecs**
   - `teamspeak-js/docs/streams.md` (L183-L186) recommends restricting browser offers to `video/VP8` and `video/H264`; `teamspeak-go/stream/e2e/e2e_test.go` (L131) uses `webrtc.MimeTypeVP8`; audio uses standard WebRTC Opus (`audio/opus`, 48 kHz, 2 ch).
   - Neither SDK inspects or hardcodes video/audio codec negotiation inside `stream`; codec support depends on the official TS6 client's embedded WebRTC engine (Chromium/libwebrtc-based) and the plugin's Pion `MediaEngine`.

5. **Renegotiation**
   - `ViewerPeer.SendOffer` and `Peer.OnOffer` are implemented, **but bidirectional SDP renegotiation has NOT been verified live against the official TS6 client** (`refs/teamspeak-js/docs/compatibility.md#L17`, `refs/teamspeak-go/stream/peer.go#L264-L268`). Avoid relying on mid-stream renegotiation if possible (negotiate audio + video transceivers upfront).

6. **Channel Switch Behavior**
   - **Server**: Does **not** stop a stream when the publisher or a viewer changes channels; signalling continues across channels (`refs/teamspeak-go/stream/live_streams_test.go#L540-L567`).
   - **Official TS6 client**: Automatically leaves any stream it is **watching** upon switching channels (publisher receives `notifystreamclientleft` → `PeerCauseLeft`).
   - **Stale list edge case**: A stream that stops while its publisher is in another channel is not reported to clients in the original channel; it remains in `List()` until the connection ends or a `Watch` attempt triggers error `5635` (`StreamNotFound`), which evicts it locally as `EndCauseGone` (`refs/teamspeak-go/stream/live_streams_test.go#L1090-L1130`).

---

## 3. Implementation Status in `teamspeak-go`: Implemented vs. Missing

### Already Implemented & Tested in `teamspeak-go`
The `stream` package comprises **~10,340 LOC** across implementation + unit, fuzz, stress, live TS6 integration, and Pion e2e tests:

- **Full TS3/TS6 Voice Protocol Client** (`client/`, `identity/`, `versions/`, `internal/transport/`, `internal/handshake/`, `internal/crypto/`):
  - Complete UDP transport, packet reassembly, QuickLZ decompression, ACK/resend, EAX crypto, RSA puzzle, `initivexpand2`/`clientek`, SRV/TSDNS resolution, reconnect loop, flood-control middleware, `ServerView` & `ChannelTree`, and TS6 SHA-256 UID auto-detection.
- **Complete TS6 Stream Signalling State Machine** (`stream/`):
  - `Streams` manager (`refs/teamspeak-go/stream/streams.go`, `refs/teamspeak-go/stream/session.go`): `New`, `Supported`, `List`, `Get`, `Publish`, `Watch`, `Close`, ordered single-goroutine event bus with panic recovery & 256-event pre-handler buffering (`refs/teamspeak-go/stream/topic.go`).
  - Discovery (`rescan`, `onClientEnter`, `onClientUpdated`, `requeststreaminfo`, `goneGrace` 2s timer).
  - Publishing (`Published`, `JoinRequest`, `ViewerPeer`, `refs/teamspeak-go/stream/publish.go`): concurrent same-name `setupstream` correlation by `return_code`, abandoned-publish orphan cleanup (`announceWindow = 5s`), out-of-view requester UID lookup (`clientgetuidfromclid`), `RememberDenied` 1024-UID LRU, `RequestWithdrawn`/`RequestEnded` notifications.
  - Watching (`View`, `Peer`, `refs/teamspeak-go/stream/peer.go`): offer delivery, early-candidate buffering, `Answer`, `SendCandidate`, `SendSignal`, `Leave`/`Close`, withdrawal on timeout/cancel.
  - Interop guards: `maxCommandLineBytes = 9150` pre-send check, `WarningOfferWithoutAudio`, `TransportP2P` enforcement.
- **Test Coverage**:
  - Unit, fuzz, and stress tests: `wire_test.go` (540 LOC), `streams_test.go` (852 LOC), `watch_test.go` (1,015 LOC), `requests_test.go` (1,190 LOC), `lifecycle_test.go` (218 LOC), `fuzz_test.go` (242 LOC), `stress_test.go` (91 LOC).
  - Live TS6 server integration tests: `live_streams_test.go` (1,173 LOC) covering discovery, multi-stream, signalling byte-for-byte fidelity, denial/remembered denial, withdrawals, channel switching, payload limit boundary (exact 9,150-byte line), 40-candidate burst, cross-channel lookup, orphan stop, and TS3 graceful refusal.
  - Live Pion WebRTC e2e test: `refs/teamspeak-go/stream/e2e/e2e_test.go` (404 LOC) proving ICE connection and RTP delivery between two `pion/webrtc/v4` peers over a live TS6 server using dummy 400-byte VP8 frames.

### Missing (Must Be Built for the TS3 Plugin)
1. **Media Capture (Windows x64)**: Screen/monitor/window capture (DXGI Desktop Duplication / Windows.Graphics.Capture), webcam capture (Media Foundation), and system/application loopback audio capture (WASAPI).
2. **Hardware/Software Video & Audio Codecs**: H.264/VP8/AV1 hardware encoding & decoding (NVENC, AMF, Intel QSV, or Media Foundation MFT / FFmpeg) and Opus audio encoding & decoding for stream audio (separate from TS3 voice).
3. **Production WebRTC Media Pipeline**:
   - Custom Pion `MediaEngine` codec filtering to keep SDP well under 9,150 bytes.
   - Multi-viewer fanout (1 encoded video/audio stream shared across N `PeerConnection`s, keyframe/PLI generation on new viewer join or RTCP PLI receipt).
   - Adaptive bitrate / congestion control handling (TWCC/REMB feedback → encoder bitrate adjustment).
   - ICE server configuration UI/defaults (STUN + optional TURN) and ICE restart / error recovery.
   - Receive-side RTP depacketization (`samplebuilder`), jitter buffering, A/V sync, and frame rendering.
4. **TS3 Plugin Native Integration & UI**:
   - TS3 Plugin SDK C/C++ DLL (`ts3plugin_init`, `ts3plugin_onConnectStatusChangeEvent`, `ts3plugin_onClientMoveEvent`, `ts3plugin_initMenus`, `ts3plugin_onMenuItemEvent`, etc.).
   - Native video viewer window (D3D11/DXGI swapchain or Qt widget), stream picker / viewer approval UI, stream settings (resolution, FPS, bitrate, audio toggle, STUN/TURN settings), and audio playback.
5. **IPC / Process Architecture**:
   - Bridge between the TS3 C++ plugin DLL and the Go companion/WebRTC engine (either local IPC via Named Pipes / WebSocket / gRPC to a sidecar Go `.exe`, or in-process CGO `c-shared` Go DLL — sidecar `.exe` keeps pure Go `CGO_ENABLED=0` and crash-isolates the TS3 client).

---

## 4. Differences & Extra Protocol Details in `teamspeak-js` vs. `teamspeak-go`

Both SDKs share identical wire protocol semantics (`refs/teamspeak-go/docs/compatibility.md#L17-L97`, `refs/teamspeak-js/docs/compatibility.md#L40-L56`), but inspecting `teamspeak-js/src/stream/`, `docs/`, `examples/`, and `test/seam/live/stream/` reveals several notable differences and extra protocol details:

1. **Extra Protocol Details Verified in `teamspeak-js`**:
   - **`requeststreaminfo` echoes `return_code`**: Explicitly pinned by a live test in `refs/teamspeak-js/test/seam/live/stream/streams.integration.test.ts#L931-L947` and documented in `refs/teamspeak-js/docs/voice-protocol-responses.md#L22-L24` — every `notifystreaminfo` reply (including the empty row for a non-streaming client) echoes the request's `return_code`.
   - **`setupstream` notification ordering**: Documented in `refs/teamspeak-js/src/stream/wire.ts#L139-L143` that on TS6 `6.0.0-beta13.1`, `notifystreamstarted` arrived *before* the `error id=0` line in **500 of 500** measurements.
   - **Experimental stability freeze conditions**: `refs/teamspeak-js/docs/compatibility.md#L17` explicitly records why `@honeybbq/teamspeak/stream` remains `@experimental`: until TS6 GA freezes `setupstream`/`streamsignaling` JSON payloads and bidirectional SDP renegotiation (`sendOffer`) is verified against the official TS6 client.
   - **Extra codec-trimming snippet & live viewer example**: `refs/teamspeak-js/docs/streams.md#L183-L186` includes an explicit `setCodecPreferences` example filtering to `VP8|H264`, and `refs/teamspeak-js/examples/stream-watch.ts` + `refs/teamspeak-js/test/seam/live/stream/webrtc.integration.test.ts` demonstrate live `werift` integration and per-command wire-byte measurement via `LineMiddleware`.

2. **Implementation Differences Between `teamspeak-go` and `teamspeak-js`**:
   - **Reconnect rescan**: `teamspeak-go` subscribes to `h.OnConnected` and calls `s.rescan()` on reconnect (`refs/teamspeak-go/stream/streams.go#L165`) and tracks `client.Session()` numbers so disconnects do not tear down sessions started on a subsequent connection (`refs/teamspeak-go/stream/session.go#L224-L226`). `teamspeak-js` only scans `client.view.clients` in the `Streams` constructor and does not subscribe to `"connected"` (`refs/teamspeak-js/src/stream/streams.ts#L165-L195`).
   - **Shutdown semantics**: Go's `Close(ctx) error` blocks (up to `ctx` / `goodbyeTimeout = 5s`) waiting for farewell `stopstream`/`joinstreamrequest` commands and abandoned-publish stops, returning joined errors (`refs/teamspeak-go/stream/streams.go#L387-L441`); JS's `dispose()` is synchronous/fire-and-forget and routes failures to the `"error"` event (`refs/teamspeak-js/src/stream/streams.ts#L230-L235`, L810-L814).
   - **Watch withdrawal detection**: JS tracks `sent` explicitly via `CommandOptions.onSent` callback (`refs/teamspeak-js/src/stream/streams.ts#L406-L435`); Go infers it via `mayHaveBeenSent(err)` (checking whether `context.Canceled`/`DeadlineExceeded` was wrapped with the command name, `refs/teamspeak-go/stream/session.go#L766-L772`).
   - **Watch target & re-watch during leave**: Go's `Watch(ctx, id, WatchOptions{ClientID})` allows watching an unlisted stream ID by specifying `ClientID`, and keeps `w.closing = true` while `Leave()` is in flight so a concurrent `Watch` returns `ErrAlreadyWatching` (`refs/teamspeak-go/stream/peer.go#L177-L202`). JS's `watch(target)` accepts `string | StreamInfo` and removes the watch entry before `leave` completes (`refs/teamspeak-js/src/stream/peer.ts#L106-L109`).
   - **JSON encoding nuance**: Go's `encoding/json` escapes Unicode `U+2028` and `U+2029` whereas JS's `JSON.stringify` emits them raw (`refs/teamspeak-go/docs/compatibility.md#L56-L58`).
   - **Types & events**: Go uses numeric `Source`/`Accessibility`/`Transport` with `String()`, pointer fields on `Info`, `On...` handlers on a single ordered goroutine, and `EndCauseShutdown`/`PeerCauseShutdown`; JS uses string unions, `undefined`, synchronous `Emitter` with `queueMicrotask` rethrow, and `"disposed"`.

---

## 5. Relevant Insights from `teamspeak6-server` (`v6.0.0-beta15.1`)

From `refs/teamspeak6-server/README.md`, `refs/teamspeak6-server/CONFIG.md`, and `refs/teamspeak6-server/LICENSE.md`:

1. **Slot Limits & Licensing (`README.md` L17-L26)**
   - Ships with a **32-slot Beta License**, renewed every 2 months throughout the beta period.
   - **No larger license can currently be purchased or upgraded to** for TS6.
   - **TS3 Server licenses are incompatible** with TS6, and there is no migration path yet.
   - *Design impact*: Because self-hosted TS6 beta servers are capped at 32 slots, **on-demand companion connection** (consuming a slot only while actively streaming/watching) is strongly preferable to every plugin user permanently consuming 2 slots.

2. **No Stream / WebRTC / ICE / SFU Server Configuration (`CONFIG.md` L1-L830)**
   - `tsserver.yaml` and all CLI/env flags cover only UDP voice (`9987`), TCP file transfer (`30033`), S3 file transfer (`--s3ft-*`), SQLite/MariaDB database, SSH/HTTP/HTTPS ServerQuery (with guest access enabled by default since `6.0.0-beta13`, `CONFIG.md` L82-L102), Prometheus metrics (`9187`), and shared packet thread pools (`--threads-pool-*`, `--threads-*`, 4 MiB UDP socket buffers).
   - **Zero streaming, WebRTC, STUN, TURN, or SFU parameters** exist in `CONFIG.md` or the compose examples. Stock self-hosted TS6 servers act purely as P2P WebRTC signalling relays (`STREAM_P2P`).

3. **Version Gap to Verify (`beta13.1` vs `beta15.1`)**
   - Both `teamspeak-go` and `teamspeak-js` live test suites were verified against `6.0.0-beta13.1` (with TS6 client `6.0.0-beta5`). Since `teamspeak6-server` is now at `6.0.0-beta15.1`, running `teamspeak-go`'s live `stream` and `stream/e2e` suites against `6.0.0-beta15.1` (and current TS6 client) is an essential first validation step before plugin development.

4. **Legal / Terms Note (`LICENSE.md`)**
   - TeamSpeak's GTC §5.3 restricts the official TS6 Client to official TS6 Servers and §7.3 prohibits reverse engineering/decompiling TeamSpeak software. Using MIT-licensed open-source protocol libraries (`teamspeak-go`, `pion/webrtc`) with a third-party TS3 plugin operates outside TeamSpeak's proprietary TS6 client binaries, though compatibility remains subject to undocumented protocol changes during TS6 beta.

---

## 6. Key `pion/webrtc` v4 Capabilities for Windows x64

1. **Pure Go, Zero CGO**
   - Verified zero `import "C"` across all files in `pion-webrtc` (and `teamspeak-go`).
   - Compiles natively or cross-compiles to `GOOS=windows GOARCH=amd64 CGO_ENABLED=0` with no C compiler, OpenSSL, or libwebrtc dependency. All ICE (`pion/ice/v4`), STUN (`pion/stun/v4`), TURN (`pion/turn/v5`), DTLS (`pion/dtls/v3`), SRTP (`pion/srtp/v3`), RTP/RTCP (`pion/rtp`, `pion/rtcp`), SDP (`pion/sdp/v3`), and SCTP (`pion/sctp`) are implemented in pure Go (`refs/pion-webrtc/go.mod#L5-L21`).

2. **Codecs & RTP Packetization / Depacketization**
   - **MIME Constants** (`refs/pion-webrtc/mimetype.go#L6-L46`): `MimeTypeH264` (`video/H264`), `MimeTypeH265` (`video/H265`), `MimeTypeVP8` (`video/VP8`), `MimeTypeVP9` (`video/VP9`), `MimeTypeAV1` (`video/AV1`), `MimeTypeOpus` (`audio/opus`), `MimeTypeG722`, `MimeTypePCMU`, `MimeTypePCMA`, `MimeTypeRTX`, `MimeTypeFlexFEC03`.
   - **Default Registered Codecs** (`(*MediaEngine).RegisterDefaultCodecs`, `refs/pion-webrtc/mediaengine.go#L69-L238`):
     - Audio: Opus (48 kHz, 2 ch, `minptime=10;useinbandfec=1`, PT 111), G.722, PCMU, PCMA.
     - Video (+ paired RTX PTs and `goog-remb`, `ccm fir`, `nack`, `nack pli` feedback): VP8 (PT 96), H.264 × 6 profiles (`42001f`, `42e01f`, `4d001f`, `64001f` across `packetization-mode=0/1`), H.265 (PT 116), AV1 (PT 45), VP9 (`profile-id=0` & `profile-id=2`).
   - **SDP Size Optimization for TS6**: Create a custom `MediaEngine` with `webrtc.NewAPI(webrtc.WithMediaEngine(m), webrtc.WithInterceptorRegistry(i), webrtc.WithSettingEngine(s))` (`refs/pion-webrtc/api.go#L28-L96`), registering only required codecs (e.g., Opus + H.264 `42e01f`/`42001f` + VP8 + AV1), and/or call `(*RTPTransceiver).SetCodecPreferences` (`refs/pion-webrtc/rtptransceiver.go#L79-L95`) to keep SDP offers far under TS6's 9,150-byte limit.
   - **Built-in RTP Payloaders** (`payloaderForCodec`, `refs/pion-webrtc/mediaengine.go#L882-L904`): `H264Payloader`, `H265Payloader`, `OpusPayloader`, `VP8Payloader{EnablePictureID: true}`, `VP9Payloader`, `AV1Payloader`, `G722Payloader`, `G711Payloader` (at `outboundMTU = 1200`, `refs/pion-webrtc/constants.go#L43`).
   - **Sending & Multi-Viewer Fanout** (`refs/pion-webrtc/track_local_static.go#L170-L416`):
     - `TrackLocalStaticSample.WriteSample(media.Sample)` handles RTP packetization, timestamp scaling, and sequence numbering.
     - A single `TrackLocalStaticSample` / `TrackLocalStaticRTP` can be added to **multiple `PeerConnection`s simultaneously**: `TrackLocalStaticRTP.writeRTP` (L190-L214) clones the RTP header per binding and rewrites each viewer's negotiated `SSRC` and `PayloadType`, isolating per-peer header extensions—ideal for 1-to-N P2P screen-share fanout without re-encoding per viewer (as long as viewers negotiate the same video codec).
   - **Receiving & Frame Reassembly**:
     - `(*TrackRemote).ReadRTP()` / `Read()` (`refs/pion-webrtc/track_remote.go#L118-L212`).
     - `pkg/media/samplebuilder.SampleBuilder` (`refs/pion-webrtc/pkg/media/samplebuilder/samplebuilder.go#L16-L70`) reorders RTP packets and reconstructs complete codec frames via `pion/rtp/codecs` depacketizers (`H264Packet`, `VP8Packet`, `AV1Depacketizer`, `OpusPacket`). Helper readers/writers also exist under `pkg/media/` (`h264reader`, `h264writer`, `h265reader`, `h265writer`, `ivfreader`, `ivfwriter`, `oggreader`, `oggwriter`).

3. **RTCP Feedback: PLI, FIR, NACK, TWCC, and Congestion Control** (`refs/pion-webrtc/interceptor.go#L26-L300`)
   - `RegisterDefaultInterceptors` (L26-L73) automatically wires:
     - **NACK** (`ConfigureNackWithOptions`, L142-L162): registers `nack` + `nack pli` feedback and adds both NACK generator (viewer requests retransmits) and NACK responder (publisher retransmits buffered RTP packets).
     - **RTCP SR/RR** (`ConfigureRTCPReportsWithOptions`, L120-L135): Sender & Receiver Reports.
     - **TWCC Receiver Feedback** (`ConfigureTWCCSenderWithOptions`, L190-L217): registers `transport-cc` feedback + `sdp.TransportCCURI` header extension on audio & video and generates TWCC RTCP reports.
     - **Stats & Simulcast headers** (`ConfigureStatsInterceptorWithOptions`, `ConfigureSimulcastExtensionHeaders`).
   - **Optional Interceptors**:
     - `ConfigureTWCCHeaderExtensionSender` (L166-L185): stamps outgoing RTP packets with TWCC sequence numbers so the remote TS6 client can send TWCC reports back to the publisher.
     - `ConfigureCongestionControlFeedback` (L221-L237): RFC 8888 CCFB.
     - `ConfigureFlexFEC03` (L261-L290): Forward Error Correction.
   - **Application-Level PLI / RTCP**:
     - **Viewer requesting keyframe**: `(*PeerConnection).WriteRTCP([]rtcp.Packet{&rtcp.PictureLossIndication{MediaSSRC: uint32(track.SSRC())}})` (`refs/pion-webrtc/peerconnection.go#L2864-L2868`).
     - **Publisher receiving PLI/FIR/REMB/TWCC**: Read continuously from `(*RTPSender).ReadRTCP()` (`refs/pion-webrtc/rtpsender.go#L429`) to trigger IDR keyframes on `*rtcp.PictureLossIndication` / `*rtcp.FullIntraRequest` and prevent RTCP buffer stalls (note: Pion requires draining `sender.Read` / `sender.ReadRTCP` on every `RTPSender`, as seen in `refs/teamspeak-go/stream/e2e/e2e_test.go#L139-L148`).

4. **ICE, STUN, TURN & Windows Networking Controls**
   - `webrtc.Configuration` (`refs/pion-webrtc/configuration.go#L12-L62`) + `webrtc.ICEServer` (`refs/pion-webrtc/iceserver.go#L15-L78`): full support for `stun:`, `stuns:`, `turn:`, `turns:` URLs with `ICECredentialTypePassword` and `ICECredentialTypeOauth`, `ICETransportPolicy` (`All` / `Relay`), `BundlePolicy`, `RTCPMuxPolicy`, and `ICECandidatePoolSize`.
   - `webrtc.SettingEngine` (`refs/pion-webrtc/settingengine.go#L172-L468`): fine-grained controls useful on Windows desktops, including `SetEphemeralUDPPortRange`, `SetNetworkTypes` (UDP4/UDP6/TCP4/TCP6), `SetInterfaceFilter` / `SetIPFilter` (to exclude virtual VPN/WSL/Hyper-V adapters that bloat ICE candidates), `SetICETimeouts`, `SetSTUNGatherTimeout`, `SetICEMulticastDNSMode`, `SetIncludeLoopbackCandidate`, and `SetNAT1To1IPs`.

---

## Key Architectural Takeaways for the TS3 Plugin Plan

1. **Companion Process Architecture**: Run a pure-Go (`CGO_ENABLED=0`) Windows x64 sidecar binary embedding `teamspeak-go` + `pion/webrtc/v4`, communicating over local IPC (e.g., Windows Named Pipe / loopback WebSocket + shared memory for video frames) with a lightweight TS3 C++ plugin DLL.
2. **Slot & Voice Hygiene**: Connect the `teamspeak-go` companion **on-demand** (or as a muted/away/no-hardware client via `UpdateClient` with `IsOutputMuted=true`, `IsInputMuted=true`, `HasInputHardware=false`, `HasOutputHardware=false`, `IsAway=true`) using a dedicated companion identity (`level >= 8`, persisted locally) so it never hits `i_client_max_clones_uid` and never triggers server voice forwarding.
3. **TS6 Interop Checklist**:
   - Gate on `STREAM_P2P` in `ServerCapabilities().Extensions`.
   - Always include a `sendonly` `m=audio` transceiver in publisher offers (even for video-only streams).
   - Register a minimal Pion `MediaEngine` (Opus + H.264/VP8/AV1) and use trickle ICE to stay comfortably below the 9,150-byte escaped command-line limit.
   - Always send `view.Answer` before `view.SendCandidate`.
   - Provide default STUN servers (and configurable TURN servers) because TS6 server provides none.
   - Verify live `teamspeak-go/stream` + `stream/e2e` against `teamspeak6-server 6.0.0-beta15.1` and a current official TS6 client early.

