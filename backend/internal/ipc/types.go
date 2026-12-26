package ipc

import "encoding/json"

// MaxLineBytes is the maximum NDJSON frame size allowed by the IPC contract (1 MiB).
const MaxLineBytes = 1 << 20

// Message type constants matching docs/IPC_CONTRACT.md verbatim.
const (
	// Plugin -> Backend
	TypeServerConnected    = "server_connected"
	TypeServerDisconnected = "server_disconnected"
	TypeChannelChanged     = "channel_changed"
	TypeClientsSnapshot    = "clients_snapshot"
	TypePeerStream         = "peer_stream"
	TypeUIAction           = "ui_action"
	TypeShutdown           = "shutdown"

	// Backend -> Plugin
	TypeAuth        = "auth"
	TypeStateUpdate = "state_update"
	TypeNotifyUser  = "notify_user"
)

// Supported ui_action values.
const (
	ActionOpenPanel             = "open_panel"
	ActionWatchClient           = "watch_client"
	ActionStartStream           = "start_stream"
	ActionStopStream            = "stop_stream"
	ActionOpenSettings          = "open_settings"
	ActionRefreshStreams        = "refresh_streams"
	ActionSetLocalNotifications = "set_local_notifications"
)

// Envelope is used for initial type-based dispatch via json.RawMessage.
type Envelope struct {
	Type string `json:"type"`
}

// ClientInfo describes a client as reported by the TS3 plugin.
type ClientInfo struct {
	CLID      uint16 `json:"clid"`
	UID       string `json:"uid"`
	Nick      string `json:"nick"`
	ChannelID uint64 `json:"channel_id"`
}

// ServerConnectedMsg is sent by the TS3 plugin when TS3 connects to a server.
type ServerConnectedMsg struct {
	Type                 string       `json:"type"`
	HandlerID            uint64       `json:"handler_id"`
	Host                 string       `json:"host"`
	Port                 uint16       `json:"port"`
	ServerPassword       string       `json:"server_password"`
	ServerUID            string       `json:"server_uid"`
	ServerName           string       `json:"server_name"`
	ServerVersion        string       `json:"server_version"`
	CapabilityExtensions string       `json:"capability_extensions"`
	StreamP2P            bool         `json:"stream_p2p"`
	SelfCLID             uint16       `json:"self_clid"`
	SelfUID              string       `json:"self_uid"`
	SelfNick             string       `json:"self_nick"`
	ChannelID            uint64       `json:"channel_id"`
	ChannelName          string       `json:"channel_name"`
	ChannelPath          string       `json:"channel_path"`
	ChannelPassword      string       `json:"channel_password"`
	Clients              []ClientInfo `json:"clients"`
}

// ServerDisconnectedMsg is sent by the TS3 plugin when TS3 disconnects.
type ServerDisconnectedMsg struct {
	Type      string `json:"type"`
	HandlerID uint64 `json:"handler_id"`
}

// ChannelChangedMsg is sent by the TS3 plugin when the local TS3 user switches channels.
type ChannelChangedMsg struct {
	Type            string `json:"type"`
	HandlerID       uint64 `json:"handler_id"`
	ChannelID       uint64 `json:"channel_id"`
	ChannelName     string `json:"channel_name"`
	ChannelPath     string `json:"channel_path"`
	ChannelPassword string `json:"channel_password"`
}

// ClientsSnapshotMsg carries the current TS3 visible client roster.
type ClientsSnapshotMsg struct {
	Type      string       `json:"type"`
	HandlerID uint64       `json:"handler_id"`
	Clients   []ClientInfo `json:"clients"`
}

// PeerStreamMsg relays zero-slot TS3<->TS3 stream discovery announcements received
// via TS3 sendPluginCommand so streams are associated with the real TS3 user.
type PeerStreamMsg struct {
	Type          string `json:"type"`
	HandlerID     uint64 `json:"handler_id"`
	Active        bool   `json:"active"`
	StreamID      string `json:"stream_id"`
	RealCLID      uint16 `json:"real_clid"`
	RealUID       string `json:"real_uid"`
	RealNick      string `json:"real_nick"`
	CompanionCLID uint16 `json:"companion_clid"`
	ChannelID     uint64 `json:"channel_id"`
	Source        string `json:"source"`
	Audio         bool   `json:"audio"`
	Name          string `json:"name"`
}

// UIActionMsg is sent by the TS3 plugin when the user triggers a menu/hotkey/command action.
type UIActionMsg struct {
	Type            string `json:"type"`
	Action          string `json:"action"`
	HandlerID       uint64 `json:"handler_id"`
	TargetCLID      uint16 `json:"target_clid"`
	TargetUID       string `json:"target_uid"`
	TargetNick      string `json:"target_nick"`
	TargetChannelID uint64 `json:"target_channel_id"`
	Value           string `json:"value,omitempty"`
}

// ShutdownMsg instructs the backend to exit cleanly.
type ShutdownMsg struct {
	Type string `json:"type"`
}

// AuthMsg MUST be the first message sent from the backend to the plugin.
type AuthMsg struct {
	Type    string `json:"type"`
	Token   string `json:"token"`
	UIURL   string `json:"ui_url"`
	UIToken string `json:"ui_token"`
}

// StreamInfo describes an active TS6 stream shared across IPC and UI WebSocket state.
type StreamInfo struct {
	ID        string `json:"id"`
	CLID      uint16 `json:"clid"`
	OwnerUID  string `json:"owner_uid"`
	OwnerNick string `json:"owner_nick"`
	RealCLID  uint16 `json:"real_clid,omitempty"`
	RealUID   string `json:"real_uid,omitempty"`
	RealNick  string `json:"real_nick,omitempty"`
	ChannelID uint64 `json:"channel_id"`
	Name      string `json:"name"`
	Source    string `json:"source"`
	Audio     bool   `json:"audio"`
	Viewers   int    `json:"viewers"`
	Watching  bool   `json:"watching"`
	IsSelf    bool   `json:"is_self"`
	ViaPeer   bool   `json:"via_peer,omitempty"`
}

// StateUpdateMsg reports backend/companion/stream state back to the TS3 plugin and UI.
type StateUpdateMsg struct {
	Type                     string       `json:"type"`
	HandlerID                uint64       `json:"handler_id"`
	CompanionConnected       bool         `json:"companion_connected"`
	CompanionCLID            uint16       `json:"companion_clid"`
	CompanionNick            string       `json:"companion_nick"`
	ConnectionMode           string       `json:"connection_mode"`
	LocalStreamNotifications bool         `json:"local_stream_notifications"`
	StreamP2P                bool         `json:"stream_p2p"`
	PublishingStreamID       string       `json:"publishing_stream_id"`
	WatchingStreamIDs        []string     `json:"watching_stream_ids"`
	ActiveStreams            []StreamInfo `json:"active_streams"`
	Error                    string       `json:"error"`
	ErrorKind                string       `json:"error_kind,omitempty"`
}

// NotifyUserMsg asks the TS3 plugin to show a notification/chat line to the user.
type NotifyUserMsg struct {
	Type      string `json:"type"`
	HandlerID uint64 `json:"handler_id"`
	Level     string `json:"level"`
	Message   string `json:"message"`
}

// Message wraps an incoming Plugin -> Backend frame with its extracted type and raw JSON.
type Message struct {
	Type string
	Raw  json.RawMessage
}

// Handlers groups typed callbacks for incoming Plugin -> Backend IPC messages.
type Handlers struct {
	OnServerConnected    func(ServerConnectedMsg)
	OnServerDisconnected func(ServerDisconnectedMsg)
	OnChannelChanged     func(ChannelChangedMsg)
	OnClientsSnapshot    func(ClientsSnapshotMsg)
	OnPeerStream         func(PeerStreamMsg)
	OnUIAction           func(UIActionMsg)
	OnShutdown           func(ShutdownMsg)
	OnUnknown            func(msgType string, raw json.RawMessage)
}
