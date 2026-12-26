# Technical Analysis Report: TeamSpeak 3 Plugin SDK & `ts3video` for Native TeamSpeak 6 Streaming

---

## 1. TeamSpeak 3 Plugin SDK (`refs/ts3client-pluginsdk`) Inventory

### 1.1 Version, Git Provenance, and License

| Field | Value | Source |
| :--- | :--- | :--- |
| **`PLUGIN_API_VERSION`** | **`26`** | `refs/ts3client-pluginsdk/src/plugin.c#L35` |
| **Git Commit** | `4aa90a53aa150cbf81e13bc97e68c0431b26499f` (`2023-07-31 12:48:30 +0200`, `"update readme"`) | `refs/ts3client-pluginsdk` |
| **Remote** | `https://github.com/teamspeak/ts3client-pluginsdk.git` | `refs/ts3client-pluginsdk` |
| **License** | **Proprietary / All Rights Reserved** (`Copyright © TeamSpeak Systems GmbH. All rights reserved.`). No open-source `LICENSE` file is included. | `refs/ts3client-pluginsdk/README.md#L16-L18` |

### 1.2 Exported Plugin Functions and Callbacks (`refs/ts3client-pluginsdk/src/plugin.h`)

The SDK defines **116** `PLUGINS_EXPORTDLL` (`extern "C"`) exports across 5 categories:

#### A. Required Functions (8 — TS3 refuses to load the plugin if any are missing)
Defined in `refs/ts3client-pluginsdk/src/plugin.h#L20-L28` and `refs/ts3client-pluginsdk/src/plugin.c#L60-L162`:
- `const char* ts3plugin_name()`
- `const char* ts3plugin_version()`
- `int ts3plugin_apiVersion()` *(must return `26`)*
- `const char* ts3plugin_author()`
- `const char* ts3plugin_description()`
- `void ts3plugin_setFunctionPointers(const struct TS3Functions funcs)`
- `int ts3plugin_init()` *(returns `0` success, `1` failure with error dialog, `-2` silent failure)*
- `void ts3plugin_shutdown()`

#### B. Optional Functions (12)
Defined in `refs/ts3client-pluginsdk/src/plugin.h#L30-L42`:
- Configuration: `ts3plugin_offersConfigure()`, `ts3plugin_configure(void* handle, void* qParentWidget)`
- Identity/Memory: `ts3plugin_registerPluginID(const char* id)`, `ts3plugin_freeMemory(void* data)`, `ts3plugin_requestAutoload()`
- Slash Commands: `ts3plugin_commandKeyword()`, `ts3plugin_processCommand(uint64 serverConnectionHandlerID, const char* command)`
- Active Tab: `ts3plugin_currentServerConnectionChanged(uint64 serverConnectionHandlerID)`
- Info Frame: `ts3plugin_infoTitle()`, `ts3plugin_infoData(uint64 serverConnectionHandlerID, uint64 id, enum PluginItemType type, char** data)`
- UI Registration: `ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon)`, `ts3plugin_initHotkeys(struct PluginHotkey*** hotkeys)`

#### C. Clientlib Callbacks (39)
Defined in `refs/ts3client-pluginsdk/src/plugin.h#L44-L86`:
- **Connection / Server**: `ts3plugin_onConnectStatusChangeEvent`, `ts3plugin_onServerEditedEvent`, `ts3plugin_onServerUpdatedEvent`, `ts3plugin_onServerErrorEvent` *(returns `int`: `1` = suppress error in chat tab)*, `ts3plugin_onServerStopEvent`, `ts3plugin_onConnectionInfoEvent`, `ts3plugin_onServerConnectionInfoEvent`
- **Channels**: `ts3plugin_onNewChannelEvent`, `ts3plugin_onNewChannelCreatedEvent`, `ts3plugin_onDelChannelEvent`, `ts3plugin_onChannelMoveEvent`, `ts3plugin_onUpdateChannelEvent`, `ts3plugin_onUpdateChannelEditedEvent`, `ts3plugin_onChannelSubscribeEvent`, `ts3plugin_onChannelSubscribeFinishedEvent`, `ts3plugin_onChannelUnsubscribeEvent`, `ts3plugin_onChannelUnsubscribeFinishedEvent`, `ts3plugin_onChannelDescriptionUpdateEvent`, `ts3plugin_onChannelPasswordChangedEvent`
- **Clients**: `ts3plugin_onUpdateClientEvent`, `ts3plugin_onClientMoveEvent`, `ts3plugin_onClientMoveSubscriptionEvent`, `ts3plugin_onClientMoveTimeoutEvent`, `ts3plugin_onClientMoveMovedEvent`, `ts3plugin_onClientKickFromChannelEvent`, `ts3plugin_onClientKickFromServerEvent`, `ts3plugin_onClientIDsEvent`, `ts3plugin_onClientIDsFinishedEvent`
- **Text & Voice / Audio**: `ts3plugin_onTextMessageEvent` *(returns `int`: `1` = ignore message)*, `ts3plugin_onTalkStatusChangeEvent`, `ts3plugin_onPlaybackShutdownCompleteEvent`, `ts3plugin_onSoundDeviceListChangedEvent`, `ts3plugin_onEditPlaybackVoiceDataEvent`, `ts3plugin_onEditPostProcessVoiceDataEvent`, `ts3plugin_onEditMixedPlaybackVoiceDataEvent`, `ts3plugin_onEditCapturedVoiceDataEvent`, `ts3plugin_onCustom3dRolloffCalculationClientEvent`, `ts3plugin_onCustom3dRolloffCalculationWaveEvent`
- **Logging**: `ts3plugin_onUserLoggingMessageEvent`

#### D. Clientlib Rare Callbacks (49)
Defined in `refs/ts3client-pluginsdk/src/plugin.h#L88-L143`:
- **Moderation & Client Events**: `ts3plugin_onClientBanFromServerEvent`, `ts3plugin_onClientPokeEvent` *(returns `int`)*, `ts3plugin_onClientSelfVariableUpdateEvent`, `ts3plugin_onClientChatClosedEvent`, `ts3plugin_onClientChatComposingEvent`, `ts3plugin_onClientDBIDfromUIDEvent`, `ts3plugin_onClientNamefromUIDEvent`, `ts3plugin_onClientNamefromDBIDEvent`, `ts3plugin_onComplainListEvent`, `ts3plugin_onBanListEvent`, `ts3plugin_onClientServerQueryLoginPasswordEvent`
- **Files**: `ts3plugin_onFileListEvent`, `ts3plugin_onFileListFinishedEvent`, `ts3plugin_onFileInfoEvent`, `ts3plugin_onFileTransferStatusEvent`
- **Groups & Permissions**: `ts3plugin_onServerGroupListEvent`, `ts3plugin_onServerGroupListFinishedEvent`, `ts3plugin_onServerGroupByClientIDEvent`, `ts3plugin_onServerGroupPermListEvent`, `ts3plugin_onServerGroupPermListFinishedEvent`, `ts3plugin_onServerGroupClientListEvent`, `ts3plugin_onChannelGroupListEvent`, `ts3plugin_onChannelGroupListFinishedEvent`, `ts3plugin_onChannelGroupPermListEvent`, `ts3plugin_onChannelGroupPermListFinishedEvent`, `ts3plugin_onChannelPermListEvent`, `ts3plugin_onChannelPermListFinishedEvent`, `ts3plugin_onClientPermListEvent`, `ts3plugin_onClientPermListFinishedEvent`, `ts3plugin_onChannelClientPermListEvent`, `ts3plugin_onChannelClientPermListFinishedEvent`, `ts3plugin_onClientChannelGroupChangedEvent`, `ts3plugin_onServerPermissionErrorEvent` *(returns `int`)*, `ts3plugin_onPermissionListGroupEndIDEvent`, `ts3plugin_onPermissionListEvent`, `ts3plugin_onPermissionListFinishedEvent`, `ts3plugin_onPermissionOverviewEvent`, `ts3plugin_onPermissionOverviewFinishedEvent`, `ts3plugin_onServerGroupClientAddedEvent`, `ts3plugin_onServerGroupClientDeletedEvent`, `ts3plugin_onClientNeededPermissionsEvent`, `ts3plugin_onClientNeededPermissionsFinishedEvent`
- **Logs / Offline Messages / Temp Passwords**: `ts3plugin_onServerLogEvent`, `ts3plugin_onServerLogFinishedEvent`, `ts3plugin_onMessageListEvent`, `ts3plugin_onMessageGetEvent`, `ts3plugin_onServerTemporaryPasswordListEvent`
- **Plugin / ClientQuery**: `ts3plugin_onPluginCommandEvent`, `ts3plugin_onIncomingClientQueryEvent`

#### E. Client UI Callbacks (8)
Defined in `refs/ts3client-pluginsdk/src/plugin.h#L145-L153`:
- `ts3plugin_onAvatarUpdated`
- `ts3plugin_onMenuItemEvent`
- `ts3plugin_onHotkeyEvent`, `ts3plugin_onHotkeyRecordedEvent`
- `ts3plugin_onClientDisplayNameChanged`
- `ts3plugin_keyDeviceName`, `ts3plugin_displayKeyText`, `ts3plugin_keyPrefix`

### 1.3 Host-Provided Function Table (`refs/ts3client-pluginsdk/include/ts3_functions.h`)

`struct TS3Functions` exposes **230** function pointers passed to the plugin via `ts3plugin_setFunctionPointers`, organized into:
- **Core / Lifecycle / Memory / Logging** (7): `getClientLibVersion`, `getClientLibVersionNumber`, `spawnNewServerConnectionHandler`, `destroyServerConnectionHandler`, `getErrorMessage`, `freeMemory`, `logMessage`.
- **Sound / Preprocessor / Encoder / Playback / 3D Audio / Voice Recording** (41): device enumeration/open/close, custom audio device registration (`registerCustomDevice`, `processCustomCaptureData`, `acquireCustomPlaybackData`), wave playback, preprocessor/encoder/playback config, `setClientVolumeModifier`, 3D listener/wave/client attributes, `startVoiceRecording`/`stopVoiceRecording`.
- **Server Interaction** (27): `startConnection`, `stopConnection`, `requestClientMove`, `requestClientVariables`, `requestClientKickFromChannel`/`Server`, `requestChannelDelete`/`Move`/`Subscribe*`/`Unsubscribe*`/`Description`, `requestSendPrivate`/`Channel`/`ServerTextMsg`, `requestConnectionInfo`, `requestClientSetWhisperList`, `requestMuteClients`/`UnmuteClients`, `requestClientPoke`, `requestClientIDs`, `clientChatClosed`/`Composing`, `requestServerTemporaryPasswordAdd`/`Del`/`List`.
- **Client / Channel / Server / Connection State Queries & Mutators** (33): `getClientID`, `getClientSelfVariableAs*`/`setClientSelfVariableAs*`/`flushClientSelfUpdates`, `getClientVariableAs*`, `getClientList`, `getChannelOfClient`, `getChannelVariableAs*`/`setChannelVariableAs*`/`flushChannelUpdates`/`flushChannelCreation`, `getChannelIDFromChannelNames`, `getChannelList`, `getChannelClientList`, `getParentChannelOfChannel`, `getServerConnectionHandlerList`, `getServerVariableAs*`, `requestServerVariables`, `getConnectionStatus`, `getConnectionVariableAs*`, `cleanUpConnectionInfo`.
- **Client/Query/FileTransfer/OfflineMsg/Passwords/Bans/Complains/Permissions** (65): `requestClientDBIDfromUID`, `requestClientNamefromUID`/`DBID`, `requestClientEditDescription`, `requestClientSetIsTalker`, `requestIsTalker`, `requestSendClientQueryCommand`, file transfer APIs (17), offline messages (5), `verifyServerPassword`/`verifyChannelPassword`, ban APIs (6), complain APIs (4), server/channel/client permission APIs (26), `privilegeKeyUse`, `requestPermissionList`, `requestPermissionOverview`.
- **Property Helpers & Client UI / Bookmarks / Profiles / Recording / Convenience / Server Editing / Group Helpers** (57): `{client,channel,server}PropertyStringToFlag` & `*PropertyFlagToString`, path getters (`getAppPath`, `getResourcesPath`, `getConfigPath`, `getPluginPath`, `getDirectories`), `getCurrentServerConnectionHandlerID`, `printMessage`, `printMessageToCurrentTab`, `urlsToBB`, `sendPluginCommand`, `getServerConnectInfo`, `getChannelConnectInfo`, `createReturnCode`, `requestInfoUpdate`, `getServerVersion`, `isWhispering`, `isReceivingWhisper`, `getAvatar`, `setPluginMenuEnabled`, hotkey APIs (`showHotkeySetup`, `requestHotkeyInputDialog`, `getHotkeyFromKeyword`, `notifyKeyEvent`), `getClientDisplayName`, `getBookmarkList`, `getProfileList`, `guiConnect`, `guiConnectBookmark`, `createBookmark`, `getPermissionIDByName`, `getPermissionNameByID`, `getClientNeededPermission`, `startRecording`/`stopRecording`, batch move/kick/temp-mute helpers, `setServerVariableAs*`/`flushServerUpdates`, `{getServer,getChannel}Group{IDByName,NameByID}`.

### 1.4 Supporting Definitions Headers
- **`refs/ts3client-pluginsdk/include/plugin_definitions.h`**: `PluginConfigureOffer`, `PluginMessageTarget`, `PluginItemType`, `PluginMenuType`, `struct PluginMenuItem` (`PLUGIN_MENU_BUFSZ = 128`), `struct PluginHotkey` (`PLUGIN_HOTKEY_BUFSZ = 128`), `struct PluginBookmarkItem`, `struct PluginBookmarkList`, `PluginGuiProfile`, `PluginConnectTab`.
- **`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h`**: Core typedefs (`anyID = uint16`, `uint64`), size limits (`TS3_MAX_SIZE_*`), `Visibility`, `ConnectStatus`, `TalkStatus`, `CodecType`, `TextMessageTargetMode`, `ChannelProperties` (`CHANNEL_NAME`..`CHANNEL_UNIQUE_IDENTIFIER`, `CHANNEL_ENDMARKER`), `ClientProperties` (`CLIENT_UNIQUE_IDENTIFIER`..`CLIENT_ENCRYPTION_CIPHERS`, `CLIENT_ENDMARKER`), `VirtualServerProperties` (`VIRTUALSERVER_UNIQUE_IDENTIFIER`..`VIRTUALSERVER_LOG_FILETRANSFER`), `ConnectionProperties`, `TS3_VECTOR`, `ClientCommand`, speaker masks.
- **`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h`**: `TS3_MAX_SIZE_PLUGIN_COMMAND` (`8192`), `PluginTargetMode`, `VirtualServerPropertiesRare` (includes `VIRTUALSERVER_CAPABILITY_EXTENSIONS`, `VIRTUALSERVER_WEBRTC_CERTIFICATE`, `VIRTUALSERVER_WEBRTC_PRIVATE_KEY`, `VIRTUALSERVER_UUID`), `ChannelPropertiesRare`, `ClientPropertiesRare` (ends at `CLIENT_USER_TAG`, `CLIENT_ENDMARKER_RARE`, and `CLIENT_HW_ID = 127`), `BBCodeTags`, `CommandLinePropertiesRare` (server-only `COMMANDLINE_WEBRTC_SERVER_ENABLED`).
- **`refs/ts3client-pluginsdk/include/teamspeak/public_errors.h`**, **`refs/ts3client-pluginsdk/include/teamspeak/public_errors_rare.h`**, **`refs/ts3client-pluginsdk/include/teamlog/logtypes.h`**: Error enums (`Ts3ErrorType`, `Ts3RareErrorType`) and `LogLevel`/`LogTypes`.

---

## 2. Critical Architecture A Feasibility Check

> **Question**: Can the official TS3 Plugin SDK (API 26) send arbitrary TS3/TS6 server commands (`setupstream`, `stopstream`, `joinstreamrequest`, `respondjoinstreamrequest`, `streamsignaling`, `requeststreaminfo`), receive TS6 notifications (`notifystreamstarted`, `notifystreamsignaling`, etc.), or read `client_is_streaming` / `STREAM_P2P` capability?

### 2.1 Definitive Verdict: **NO — Architecture A is Infeasible via the Official TS3 Plugin SDK**

| Capability Required by Architecture A | Supported by Official SDK? | Evidence |
| :--- | :---: | :--- |
| Send TS6 server commands (`setupstream`, `stopstream`, `joinstreamrequest`, `respondjoinstreamrequest`, `streamsignaling`, `requeststreaminfo`) | **NO** | No raw server-command API exists in `struct TS3Functions` (`refs/ts3client-pluginsdk/include/ts3_functions.h`). |
| Receive TS6 server notifications (`notifystreamstarted`, `notifystreamsignaling`, etc.) | **NO** | No generic notification / raw packet callback exists in `refs/ts3client-pluginsdk/src/plugin.h`. |
| Read `client_is_streaming` client property | **NO** | Not defined in `ClientProperties` (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L180-L237`) or `ClientPropertiesRare` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L262-L310`). |
| Read server `STREAM_P2P` capability extension | **PARTIAL / YES (read-only string)** | `VIRTUALSERVER_CAPABILITY_EXTENSIONS` **is** defined in `VirtualServerPropertiesRare` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L233`) and readable via `getServerVariableAsString`. |

### 2.2 Detailed Evidence by API Surface

1. **`sendPluginCommand` & `ts3plugin_onPluginCommandEvent`**
   - Signatures: `refs/ts3client-pluginsdk/include/ts3_functions.h#L254` and `refs/ts3client-pluginsdk/src/plugin.h#L140`.
   - `sendPluginCommand(scHandlerID, pluginID, command, targetMode, targetIDs, returnCode)` strictly sends a **client-to-client** `plugincmd` packet relayed by the server to other clients according to `enum PluginTargetMode` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L31-L37`): `PluginCommandTarget_CURRENT_CHANNEL`, `PluginCommandTarget_SERVER`, `PluginCommandTarget_CLIENT`, or `PluginCommandTarget_CURRENT_CHANNEL_SUBSCRIBED_CLIENTS` (payload capped at `TS3_MAX_SIZE_PLUGIN_COMMAND = 8192` bytes, `refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L22`).
   - The server does **not** interpret `command` as a top-level TS3/TS6 server command; it encapsulates it as a plugin message delivered exclusively to `ts3plugin_onPluginCommandEvent` on target TS3 clients. It cannot invoke `setupstream`/`streamsignaling` on the server, nor interoperate with native TS6 clients, nor receive server-originated `notifystream*` events.

2. **`requestSendClientQueryCommand` & `ts3plugin_onIncomingClientQueryEvent`**
   - Signatures: `refs/ts3client-pluginsdk/include/ts3_functions.h#L168` (`/* Plugin related */`) and `refs/ts3client-pluginsdk/src/plugin.h#L141`.
   - This pair belongs to the **ClientQuery** subsystem (the local client-side query interface), **not** a raw remote-server wire tunnel. Commands sent through `requestSendClientQueryCommand` are dispatched locally to TS3's ClientQuery handler (or routed between ClientQuery and plugins via `onIncomingClientQueryEvent`); there is no mechanism to inject arbitrary raw protocol commands onto the TS3 UDP control stream, and no callback delivers raw unrecognized `notify*` server packets.

3. **`clientPropertyStringToFlag` / `channelPropertyStringToFlag` / `serverPropertyStringToFlag` & `get*VariableAs*`**
   - Signatures: `refs/ts3client-pluginsdk/include/ts3_functions.h#L240-L242` and `refs/ts3client-pluginsdk/include/ts3_functions.h#L294-L296`.
   - These functions map known property names to fixed `size_t` enum values from `ClientProperties`/`ClientPropertiesRare`, `ChannelProperties`/`ChannelPropertiesRare`, and `VirtualServerProperties`/`VirtualServerPropertiesRare`.
   - **`client_is_streaming` does not exist** anywhere in `ClientProperties` (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L180-L237`) or `ClientPropertiesRare` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L262-L310`; last rare client property is `CLIENT_USER_TAG`, followed by `CLIENT_ENDMARKER_RARE` and `CLIENT_HW_ID = 127`). Because TS3 3.6.2's clientlib has no enum/property slot for `client_is_streaming`, neither `clientPropertyStringToFlag("client_is_streaming", &flag)` nor `getClientVariableAs*` can retrieve it.
   - **Important exception for server capabilities**: `VIRTUALSERVER_CAPABILITY_EXTENSIONS` **does** exist in `VirtualServerPropertiesRare` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L233`, commented `//available when connected, not updated while connected`). A plugin **can** query `ts3Functions.getServerVariableAsString(scHandlerID, VIRTUALSERVER_CAPABILITY_EXTENSIONS, &str)` (or resolve the flag with `serverPropertyStringToFlag`) to inspect whether the server advertises capability tokens (such as `STREAM_P2P` if populated by the TS6 server in `virtualserver_capability_extensions`). Note that `COMMANDLINE_WEBRTC_SERVER_ENABLED` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L129`, `#ifdef SERVER` only) and `VIRTUALSERVER_WEBRTC_CERTIFICATE`/`VIRTUALSERVER_WEBRTC_PRIVATE_KEY` (`refs/ts3client-pluginsdk/include/teamspeak/public_rare_definitions.h#L235-L236`, `//internal use`) are server-internal fields and not client streaming APIs.

4. **Exhaustive Check of All Remaining Public APIs**
   - Every server-facing call in `refs/ts3client-pluginsdk/include/ts3_functions.h` (all 230 pointers) is a fixed, typed wrapper for legacy TS3 commands.
   - Every callback in `refs/ts3client-pluginsdk/src/plugin.h` (all 116 exports) is a fixed, typed legacy TS3 event. There is no generic command sender, no raw socket/UDP hook, no `onRawPacketEvent`, and no `onUnknownServerNotificationEvent`.

### 2.3 Architectural Implication
Because Architecture A is impossible via the official Plugin SDK alone, native TS6 streaming integration from TS3 requires either:
- **Companion / Sidecar Protocol Connection (Recommended)**: Keep the TS3 plugin as a clean official API-26 UI/metadata shim, and run a separate TS6-protocol-capable connection/process (e.g., sidecar helper) that connects/authenticates to the TS6 server (or speaks the TS6 streaming control/signaling + WebRTC media stack directly), OR
- **Unsupported In-Process Hooking**: Detouring TS3's internal clientlib command serializer/dispatcher (outside the official SDK, high maintenance/breakage risk per TS3 patch).

---

## 3. Metadata & UI Surfaces Cleanly Accessible via the Plugin SDK (and Edge Cases)

### 3.1 Server Metadata
| Data | API(s) | Notes / Edge Cases |
| :--- | :--- | :--- |
| **Host, Port, Server Password** | `getServerConnectInfo(scHandlerID, host, &port, password, maxLen)` (`refs/ts3client-pluginsdk/include/ts3_functions.h#L256`, `refs/ts3client-pluginsdk/src/plugin.c#L338-L356`) | Returns `0` on success, `1` on error or disconnected. `password` may be `NULL` if unneeded. **Edge case**: Server password is **only available if the user actually entered it**; if the user connected with `b_virtualserver_join_ignore_password` without entering a password, it is unavailable (`refs/ts3client-pluginsdk/src/plugin.c#L341-L343`). |
| **Server IP & Port (alt)** | `getConnectionVariableAsString(..., CONNECTION_SERVER_IP, &s)` & `getConnectionVariableAsUInt64(..., CONNECTION_SERVER_PORT, &port)` (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L294-L295`) | Only available when querying **own `clientID`**. Must free string with `ts3Functions.freeMemory`. |
| **Server Password (alt)** | `getClientSelfVariableAsString(..., CLIENT_SERVER_PASSWORD, &s)` or `getServerVariableAsString(..., VIRTUALSERVER_PASSWORD, &s)` | Same limitation: only returns the password supplied by the client on connect (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L216`, `refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L258-L260`). |
| **Server Properties** | `getServerVariableAsString`/`AsInt`/`AsUInt64`, `getServerVersion`, `getConnectionStatus`, `getCurrentServerConnectionHandlerID`, `getServerConnectionHandlerList` | Available at `STATUS_CONNECTED`+: `VIRTUALSERVER_UNIQUE_IDENTIFIER`, `VIRTUALSERVER_NAME`, `VIRTUALSERVER_VERSION`, `VIRTUALSERVER_PLATFORM`, `VIRTUALSERVER_ID`, `VIRTUALSERVER_CAPABILITY_EXTENSIONS`, `VIRTUALSERVER_UUID`. Properties like `VIRTUALSERVER_PORT`, `VIRTUALSERVER_FLAG_PASSWORD`, `VIRTUALSERVER_MAXCLIENTS` require calling `requestServerVariables()` first and waiting for `ts3plugin_onServerUpdatedEvent`. |

### 3.2 Channel Metadata
| Data | API(s) | Notes / Edge Cases |
| :--- | :--- | :--- |
| **Own / Client Channel ID** | `getChannelOfClient(scHandlerID, clientID, &channelID)` | Works for own client and any visible client. |
| **Channel Path & Password** | `getChannelConnectInfo(scHandlerID, channelID, path, password, maxLen)` (`refs/ts3client-pluginsdk/include/ts3_functions.h#L257`, `refs/ts3client-pluginsdk/src/plugin.c#L358-L388`) | Returns `0` on success, `1` on error/disconnected. `password` may be `NULL`. **Edge case**: Password is **only available if the user actually supplied it** when joining; if the user has `b_channel_join_ignore_password` and omitted it, it is unavailable (`refs/ts3client-pluginsdk/src/plugin.c#L361-L363`). |
| **Channel Tree & Members** | `getChannelList`, `getChannelClientList`, `getParentChannelOfChannel`, `getChannelIDFromChannelNames` | Lists are `0`-terminated arrays freed via `ts3Functions.freeMemory`. Clients in unsubscribed channels are not visible unless subscribed (`requestChannelSubscribe*`). |
| **Channel Variables** | `getChannelVariableAsString`/`AsInt`/`AsUInt64` | Always available for channels in view: `CHANNEL_NAME`, `CHANNEL_TOPIC`, `CHANNEL_FLAG_PASSWORD`, `CHANNEL_UNIQUE_IDENTIFIER` (Server >= 3.10.0), `CHANNEL_FLAG_ARE_SUBSCRIBED`. `CHANNEL_DESCRIPTION` requires `requestChannelDescription`. `CHANNEL_PASSWORD` only reflects the last password the client tried to use (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L131-L132`). |

### 3.3 Client Metadata & Profiles
| Data | API(s) | Notes / Edge Cases |
| :--- | :--- | :--- |
| **Client ID & Visible Clients** | `getClientID(scHandlerID, &myID)`, `getClientList(scHandlerID, &ids)` | Own ID valid once `STATUS_CONNECTED`+. `getClientList` returns `0`-terminated `anyID*` (free with `ts3Functions.freeMemory`). |
| **UID, Nickname, Display Name, DBID** | `getClientSelfVariableAsString` / `getClientVariableAsString` / `AsInt` / `AsUInt64` (`CLIENT_UNIQUE_IDENTIFIER`, `CLIENT_NICKNAME`, `CLIENT_DATABASE_ID`, `CLIENT_MYTEAMSPEAK_ID`, `CLIENT_SERVERGROUPS`, `CLIENT_TYPE`, `CLIENT_META_DATA`), `getClientDisplayName`, `requestClientDBIDfromUID` | **Critical limitation**: The SDK exposes only the **public** `CLIENT_UNIQUE_IDENTIFIER` — it does **not** expose the client's **private identity key** (needed to authenticate a second/sidecar TS3/TS6 connection as the same identity). `getProfileList(PLUGIN_GUI_IDENTITY, ...)` returns only identity profile *names*, and `getConfigPath()` locates TS3's config directory. `CLIENT_VERSION` and `CLIENT_PLATFORM` for remote clients require calling `requestClientVariables()` first (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L185-L188`). |
| **Bookmarks / Paths / Avatars** | `getBookmarkList`, `getProfileList`, `getAppPath`, `getResourcesPath`, `getConfigPath`, `getPluginPath`, `getAvatar` | `getBookmarkList` allocates a recursive tree where every `name`, `uuid`, and `PluginBookmarkList*` must be freed with `ts3Functions.freeMemory` (`refs/ts3client-pluginsdk/src/plugin.c#L207-L221`). |

### 3.4 UI Integration Surfaces
- **Menus**: `ts3plugin_initMenus` + `ts3plugin_onMenuItemEvent` + `ts3Functions.setPluginMenuEnabled`. Supports `PLUGIN_MENU_TYPE_GLOBAL` ("Plugins" menu bar, `selectedItemID = 0`), `PLUGIN_MENU_TYPE_CHANNEL` (`selectedItemID = channelID`), and `PLUGIN_MENU_TYPE_CLIENT` (`selectedItemID = clientID`). Text and icon filenames are capped at `PLUGIN_MENU_BUFSZ = 128`. Icons load from `<plugins_dir>/<plugin_filename_without_ext>/<icon>` (`refs/ts3client-pluginsdk/src/plugin.c#L538-L541`). Requires both `ts3plugin_registerPluginID` and `ts3plugin_freeMemory`.
- **Hotkeys**: `ts3plugin_initHotkeys` + `ts3plugin_onHotkeyEvent` (+ `requestHotkeyInputDialog` / `onHotkeyRecordedEvent` / `getHotkeyFromKeyword` / `showHotkeySetup`). Capped at `PLUGIN_HOTKEY_BUFSZ = 128`. Requires `ts3plugin_registerPluginID` and `ts3plugin_freeMemory`.
- **Info Frame (`infoData`)**: `ts3plugin_infoTitle` + `ts3plugin_infoData` + `ts3plugin_freeMemory` + `ts3Functions.requestInfoUpdate(scHandlerID, itemType, itemID)`. All three exports must exist or TS3 hides the row (`refs/ts3client-pluginsdk/src/plugin.c#L430-L433`). Supports **BBCode** (`[B]`, `[I]`, `[COLOR]`, `[URL]`, etc.), **not HTML** (`refs/ts3client-pluginsdk/src/plugin.c#L473`). To omit output for a given item type, set **`*data = NULL`** (note: the SDK demo at `refs/ts3client-pluginsdk/src/plugin.c#L467` has a bug writing `data = NULL;` instead of `*data = NULL;`).
- **Slash Commands**: `ts3plugin_commandKeyword()` registers `/<keyword>`; `ts3plugin_processCommand(scHandlerID, command)` receives the remainder and returns `0` if handled, `1` if unhandled.
- **Chat & Logging**: `printMessage` (`PLUGIN_MESSAGE_TARGET_SERVER` / `PLUGIN_MESSAGE_TARGET_CHANNEL`), `printMessageToCurrentTab`, `urlsToBB`, `logMessage`.

### 3.5 Critical Edge Cases: Memory, Lifecycle, and Threading
1. **Strict Cross-DLL Heap Ownership**:
   - Everything returned by TS3 (`char**`, `anyID**`, `uint64**`, `PluginBookmarkList**`, device lists) **must** be released via `ts3Functions.freeMemory(ptr)` — never plugin `free()`/`delete`.
   - Everything allocated by the plugin and returned to TS3 (`*data` in `infoData`, `*menuItems` + each `PluginMenuItem*` + `*menuIcon` in `initMenus`, `*hotkeys` + each `PluginHotkey*` in `initHotkeys`) **must** be allocated with the allocator paired with `ts3plugin_freeMemory(void* data)` (e.g., `malloc`/`free`), because TS3 invokes `ts3plugin_freeMemory` to free them.
   - `id` passed to `ts3plugin_registerPluginID(const char* id)` becomes invalid immediately after return and must be copied (`refs/ts3client-pluginsdk/src/plugin.c#L190-L198`).
2. **Initialization Order Gotcha**:
   - `ts3plugin_registerPluginID` is called **after** `ts3plugin_init()` (`refs/ts3client-pluginsdk/src/plugin.c#L190`), and `initMenus`/`initHotkeys` run after both. Thus `pluginID` is still `NULL` inside `ts3plugin_init()` (even though the demo calls `getPluginPath(..., pluginID)` in `init`!). Defer any `pluginID`-dependent work (`getPluginPath` with `pluginID`, `createReturnCode`, `setPluginMenuEnabled`) until `ts3plugin_registerPluginID` or later.
3. **Threading Rules (Qt UI Thread vs Clientlib/Audio Threads)**:
   - `ts3plugin_offersConfigure()` controls the thread on which `ts3plugin_configure(handle, qParentWidget)` runs: `PLUGIN_OFFERS_CONFIGURE_QT_THREAD` (TS3's Qt GUI thread) vs `PLUGIN_OFFERS_CONFIGURE_NEW_THREAD` (new dedicated thread) (`refs/ts3client-pluginsdk/include/plugin_definitions.h#L5-L9`).
   - `setPluginMenuEnabled()` defers visual updates until the next time a menu opens specifically *"to ensure Qt menus are not modified by any thread other the UI thread"* (`refs/ts3client-pluginsdk/src/plugin.c#L557-L561`).
   - Clientlib callbacks (`onConnectStatusChangeEvent`, `onClientMove*`, `onClientDBIDfromUIDEvent`, `onPluginCommandEvent`, etc.) execute on clientlib/network threads; voice callbacks (`onEdit*VoiceDataEvent`) execute on real-time audio threads (must never block or touch UI); `onMenuItemEvent`, `infoData`, and `QT_THREAD` `configure` execute on the Qt GUI thread. All shared plugin state must be protected with mutexes/atomics.
   - **Mandatory Shutdown Cleanup**: Any open settings/UI window owned by the plugin **must** be closed and destroyed in `ts3plugin_shutdown()` before the DLL is unloaded, or TS3 will crash (`refs/ts3client-pluginsdk/src/plugin.c#L151-L155`).
4. **UTF-8 Strings**: All strings across the plugin ABI must be UTF-8 (`refs/ts3client-pluginsdk/src/plugin.c#L50-L78`).

---

## 4. Analysis of `refs/ts3video`

### 4.1 Provenance and License
- **Git Commit / Tag**: `a6740a1a664280fe990410ca74e3dc4bd272f0db` (`2023-06-28 12:11:49 +0200`, tag `v0.15`, `"Updates to Version 0.15 with TS3 plugion API 26."`, remote `https://github.com/mfreiholz/ts3video.git`).
- **License**: **No open-source license file exists in the repository.** The only copyright notice is `AppCopyright=Copyright (C) 2015-2019 M. Freiholz Software Development` in `refs/ts3video/innosetup/all.iss#L35`. (`projects/libapp/libapp/license/*` is an internal XML license-key validator, not a repository license.) **Treat as All Rights Reserved — do not copy source code; reuse architectural concepts and public TS3 conventions only.**

### 4.2 Architecture
`ts3video` uses a **decoupled out-of-process helper architecture** split across multiple CMake subprojects (`refs/ts3video/CMakeLists.txt`):
1. **Thin TS3 Plugin DLL (`projects/ts3plugin`)**:
   - Compiles only `refs/ts3video/projects/ts3plugin/plugin_26.c` and `refs/ts3video/projects/ts3plugin/impl.cpp` into `ts3video_win64.dll` (or `ts3video_win32.dll`).
   - **Zero Qt dependency** — uses only C/C++ stdlib and Win32 API (`Windows.h`, `RegOpenKeyEx`, `ShellExecuteEx`).
   - Registers two `PLUGIN_MENU_TYPE_CHANNEL` items (`MENU_ID_CHANNEL_VIDEO_START_PRIVATE` = `"Join now"`, `MENU_ID_CHANNEL_VIDEO_START_PUBLIC` = `"Join via public server"`).
   - On menu click (`refs/ts3video/projects/ts3plugin/plugin_26.c#L731-L785`), gathers `clientId`, `getClientDisplayName`, `getChannelOfClient`, `CONNECTION_SERVER_IP`, `CONNECTION_SERVER_PORT`, `CLIENT_UNIQUE_IDENTIFIER`, then calls `requestClientDBIDfromUID`.
   - When `ts3plugin_onClientDBIDfromUIDEvent` fires (`refs/ts3video/projects/ts3plugin/plugin_26.c#L670-L675`), it calls `runClient()` (`refs/ts3video/projects/ts3plugin/impl.cpp#L112-L206`), which checks `channelId == targetChannelId`, resolves `videoclient.exe` from the Windows Registry (`HKLM\Software\mfreiholz.de\Conference Client` / `WOW6432Node`), and launches it via `ShellExecuteEx` with CLI arguments:
     `--mode ts3video --address <host> --port <port> --channelid <cid> --clientdbid <dbid> --username "<name>" [--public]`.
2. **Standalone Qt5 Video Client (`projects/videoclient`)**:
   - Full Qt5 Widgets executable (`refs/ts3video/projects/videoclient/src/main.cpp`, `refs/ts3video/projects/videoclient/CMakeLists.txt`) linking Qt5 (`Core`, `Gui`, `Widgets`, `Network`, `Multimedia`, `MultimediaWidgets`, `Concurrent`, `OpenGL`), `libvpx`, `Opus`, `humblelogging`, and custom COR/media protocol libraries.
   - `Ts3VideoStartupLogic` (`refs/ts3video/projects/videoclient/src/ts3video/ts3videostartuplogic.cpp`) checks for updates via HTTP (`api.mfreiholz.de`), looks up a conference server (falling back to `<ts3ServerAddress>:13370`), connects to `videoserver.exe`, authenticates with `ts3_client_database_id`, opens `VideoSettingsDialog`, and launches `ConferenceVideoWindow` (`QMainWindow`).
3. **Standalone Video Server (`projects/videoserver`) & TS3 ServerQuery Bridge (`projects/libqtteamspeak3`)**:
   - Custom TCP/UDP conference server (port `13370`, WebSocket status `13375`) that optionally logs into the TS3 server via ServerQuery (`refs/ts3video/projects/libqtteamspeak3/libqtteamspeak3/ts3serverquery.h`, `projects/videoserver/src/action/actionbase.cpp`) to verify `ts3_client_database_id` and allowed server groups.

### 4.3 Windows x64 Build Pipeline
- `refs/ts3video/build-win64-env.bat`: Invokes VS 2022 `vcvarsall.bat x64`, sets `OCS_BUILD_DIR_NAME=build-win-x86-64`, points `QTDIR` to `%OCS_QTDIR_X86_64%`, and calls `refs/ts3video/build-win-env.bat`.
- `refs/ts3video/build-win64-cmake.bat`: Runs `cmake -G "Visual Studio 17 2022" -A x64 -DCMAKE_INSTALL_PREFIX="%OCS_INSTALL_DIR_PATH%" -DIncludeOpenGLSupport=ON ..`.
- `refs/ts3video/cmake/compiler.cmake`: Sets `ARCH=x86-64`, `ARCH_BIT=64`, `-DNOMINMAX`, `CMAKE_CXX_STANDARD 17`.
- `refs/ts3video/projects/ts3plugin/CMakeLists.txt`: Builds `SHARED` target with `OUTPUT_NAME "ts3video_win${ARCH_BIT}"` (`ts3video_win64.dll`), `-D_CRT_SECURE_NO_WARNINGS`, and `${ts3pluginsdk_INCLUDE_DIRS}` (note: `refs/ts3video/cmake/thirdparty.cmake#L74-L76` points at `thirdparty/teamspeak3-clientpluginsdk/pluginsdk-24/include`, an uninitialized submodule listed in `refs/ts3video/.gitmodules`).
- `refs/ts3video/build-win64-release.bat`: Copies `ts3video_win64.dll` and `package.ini`, packages `ts3video.ts3_plugin`, and builds InnoSetup installers (`refs/ts3video/innosetup/conference-client.iss`), which write the HKLM install path, run VC++ redistributables, and execute `ts3video.ts3_plugin` via `shellexec waituntilterminated` (launching TS3's package installer).

### 4.4 Menus, Settings, and Windows Integration
- **Menus**: Channel context menu only (`PLUGIN_MENU_TYPE_CHANNEL`, 2 items + submenu icon `logo.png`; note `plugin_26.c` references `join-now.png`, `join-public.png`, `logo.png`, but `CMakeLists.txt` does not install them into `plugins/ts3video_win64/`).
- **Settings**: `ts3plugin_offersConfigure()` returns `PLUGIN_OFFERS_NO_CONFIGURE` (`refs/ts3video/projects/ts3plugin/plugin_26.c#L203`). Settings UI (`VideoSettingsDialog`) and persistence (`QSettings` in `ConferenceVideoWindow::loadOptionsFromConfig` / `saveOptionsToConfig`, `refs/ts3video/projects/videoclient/src/video/conferencevideowindow.h#L62-L63`) live entirely in `videoclient.exe`.
- **Windows**: **None** in the plugin DLL. All UI windows live in the separate `videoclient.exe` process, completely isolating Qt5 from TS3's process.

### 4.5 `.ts3_plugin` Packaging & `package.ini` Format
A `.ts3_plugin` installer package is a **standard ZIP archive** built via CMake's built-in tar/zip mode (`refs/ts3video/projects/ts3plugin/CMakeLists.txt#L48-L49`, `refs/ts3video/build-win64-release.bat#L37`):
```bash
cmake -E tar "cfv" "ts3video.ts3_plugin" --format=zip "package.ini" "plugins"
```
Archive structure:
```text
ts3video.ts3_plugin (ZIP)
├── package.ini
└── plugins/
    ├── ts3video_win64.dll
    └── (optional: <plugin_basename>/ icons, companion exe/assets)
```
Exact `package.ini` format generated by `refs/ts3video/projects/ts3plugin/cmake/generate-package-ini.cmake#L10-L13`:
```ini
Name = TS3VIDEO
Type = Plugin
Author = Manuel Freiholz
Version = 0.15
Platforms = win32,win64
Description = ATTENTION for Updaters:\nDeactivate the previous installed version of TS3VIDEO in the Settings->Plugins dialog before you continue with the installation.
```
*(Key fields: `Name`, `Type = Plugin`, `Author`, `Version`, `Platforms` e.g. `win64`, `Description` with literal `\n` line breaks; `Api = 26` can also be specified for package-installer compatibility gating.)*

### 4.6 Lessons That Apply vs. What Is Obsolete / Anti-Patterns
- **Apply**:
  1. **Zero-Qt Thin Plugin Shim + Out-of-Process Companion App**: Cleanly avoids Qt ABI hell, isolates media/WebRTC/GPU decoding crashes from TS3 voice, and lets the companion use modern UI/rendering stacks freely.
  2. **Pure CMake `.ts3_plugin` ZIP Packaging + `package.ini` Generation** and `<name>_win64.dll` naming.
  3. **Self-contained deployment via `ts3Functions.getPluginPath()`**: Bundle any companion executable and menu icons inside `plugins/<plugin_name>_win64/` inside the `.ts3_plugin` archive so users install with a single double-click—no InnoSetup or admin rights needed.
- **Obsolete / Avoid**:
  1. **Custom `videoserver.exe` + HTTP master lookup (`api.mfreiholz.de`) + ServerQuery bridge**: Replaced by native TS6 streaming protocol & WebRTC.
  2. **One-shot CLI launch via `ShellExecuteEx` + HKLM Registry lookup**: Cannot stream live TS3 state changes (channel moves, disconnects, incoming menu/hotkey actions, `infoData` updates) and leaks arguments (and would leak passwords!) on the process command line. Use **bidirectional local IPC** (e.g., Windows Named Pipes) instead.
  3. **32-bit Windows (`win32`), VS 2013/2015 redistributables, Qt 5.4/5.5/5.15.1**: Obsolete for modern Windows x64 TS3 3.6.2.
  4. **Concrete bugs in `ts3video`'s `plugin_26.c` & `impl.cpp` not to repeat**:
     - Unsynchronized global `_data`/`_startRequested` raced across UI thread (`onMenuItemEvent`) and clientlib thread (`onClientDBIDfromUIDEvent`).
     - Memory leak of `uniqueIdentifier` (never freed via `ts3Functions.freeMemory`, `refs/ts3video/projects/ts3plugin/plugin_26.c#L757-L780`).
     - Unchecked `strcpy`/`strcat` and unescaped `--username` quoting (command-line injection).
     - `RegQueryValueEx` bug checking stale `result` instead of `dwRet` and leaking `hkey` (`refs/ts3video/projects/ts3plugin/impl.cpp#L85-L90`).
     - `ts3plugin_infoData` sets `data = NULL;` instead of `*data = NULL;` (`refs/ts3video/projects/ts3plugin/plugin_26.c#L261`), and leftover `"test"` command keyword (`refs/ts3video/projects/ts3plugin/plugin_26.c#L225`).

---

## 5. Exact Windows x64 C/C++ Build & ABI Requirements for TS3 3.6.2

### 5.1 Target, Exports, and Calling Convention
- **Architecture**: `x86_64` / AMD64 (`-A x64` in Visual Studio / `x86_64-pc-windows-msvc`).
- **Output Filename**: `<name>_win64.dll` installed under `plugins/` (e.g., `%AppData%\TS3Client\plugins\<name>_win64.dll`).
- **API Version**: `ts3plugin_apiVersion()` must return **`26`** (`#define PLUGIN_API_VERSION 26`, `refs/ts3client-pluginsdk/src/plugin.c#L35`).
- **Calling Convention**: Standard **Microsoft x64 ABI** (Windows x64 has one unified calling convention; `__cdecl`/`__stdcall` collapse to it).
- **Linkage & Exports**:
  - Wrap all exported declarations in `extern "C"` when compiling as C++ (`refs/ts3client-pluginsdk/src/plugin.h#L16-L18`).
  - Export with `__declspec(dllexport)` (`PLUGINS_EXPORTDLL`, `refs/ts3client-pluginsdk/src/plugin.h#L10-L11`) or a `.def` file so exact unmangled symbol names are visible to `GetProcAddress`.
  - Implement all 8 required exports, plus `ts3plugin_registerPluginID` + `ts3plugin_freeMemory` (for menus/hotkeys/return codes/plugin commands) and `ts3plugin_infoTitle` + `ts3plugin_infoData` (if displaying info-frame text).
- **Struct Layout & Type ABI**:
  - `struct TS3Functions` (230 pointers = 1,840 bytes on x64) is passed **by value** to `ts3plugin_setFunctionPointers(const struct TS3Functions funcs)`. Compile SDK headers with default **8-byte struct packing** (never wrap SDK includes in `#pragma pack(1)`).
  - Match exact SDK types: `anyID` = `unsigned __int16` (2 bytes), `uint64` = `unsigned __int64` (8 bytes), enums = 32-bit `int` (`refs/ts3client-pluginsdk/include/teamspeak/public_definitions.h#L21-L22`).

### 5.2 Toolchain & CRT Linking
- **Compiler**: MSVC v143 (Visual Studio 2022) or `clang-cl` targeting `x86_64-pc-windows-msvc`.
- **CRT Strategy**:
  - Because the TS3 plugin ABI is a pure C boundary with explicit cross-DLL heap functions (`ts3Functions.freeMemory` vs `ts3plugin_freeMemory`), **static CRT linking (`/MT` in Release)** is strongly recommended for a pure C/C++ shim DLL: it produces a single self-contained DLL with zero dependency on `vcruntime140.dll`/`msvcp140.dll` versions installed on the user's machine.
  - Never ship a Debug CRT (`/MDd` or `/MTd`) build.
  - Define `-DNOMINMAX` and `-DWIN32_LEAN_AND_MEAN` when including `<Windows.h>` in C++.

### 5.3 Avoiding Qt ABI Conflicts with TS3's Bundled Qt5
TS3 3.6.2 loads its own bundled `Qt5Core.dll`, `Qt5Gui.dll`, `Qt5Widgets.dll`, etc. into `ts3client_win64.exe`. Linking a different Qt5/Qt6 build into the plugin DLL risks symbol collisions, duplicate `QApplication` state, incompatible `QWidget` vtables/layouts when casting `qParentWidget`, and crashes on TS3 client updates.

**Recommended ABI-safe patterns**:
1. **Out-of-Process Companion UI + Pure C/C++ Shim DLL (Best — proven by `ts3video`)**:
   - The plugin DLL links **no Qt libraries whatsoever** (only Win32 + static CRT `/MT`).
   - All streaming UI, video rendering (DX11/DX12/WebRTC), and settings live in a companion process launched from `ts3Functions.getPluginPath()` and driven over bidirectional local IPC (e.g., Windows Named Pipe).
   - For configuration: return `PLUGIN_OFFERS_CONFIGURE_NEW_THREAD` (or `PLUGIN_OFFERS_NO_CONFIGURE` and use a `PLUGIN_MENU_TYPE_GLOBAL` menu item) and signal the companion app to focus/open its settings window — **never** cast `void* qParentWidget` to `QWidget*`.
2. **Native Win32 Dialogs (if minimal in-process UI is needed)**:
   - Use standard Win32 APIs (`DialogBoxParamW` / `MessageBoxW`) with `PLUGIN_OFFERS_CONFIGURE_NEW_THREAD`, ignoring `qParentWidget` and guaranteeing all handles/threads are torn down in `ts3plugin_shutdown()`.
3. **Avoid**: Linking Qt5/Qt6 directly into the TS3 plugin DLL.
