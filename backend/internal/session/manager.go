package session

import (
	"context"
	"errors"
	"fmt"
	"log/slog"
	"net"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	teamspeak "github.com/honeybbq/teamspeak-go"
	"github.com/honeybbq/teamspeak-go/client"
	"github.com/honeybbq/teamspeak-go/errcode"
	"github.com/honeybbq/teamspeak-go/identity"
	"github.com/honeybbq/teamspeak-go/stream"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
)

const (
	// MaxNicknameRunes is TeamSpeak 3/6's non-SDK nickname limit.
	MaxNicknameRunes = 30
	// DefaultMinIdentityLevel is the standard TS3/TS6 server default requirement.
	DefaultMinIdentityLevel = 8
	// MaxAutoIdentityLevel bounds automatic PoW upgrades so the backend never stalls.
	MaxAutoIdentityLevel = 26

	companionConnectTimeout    = 20 * time.Second
	companionDisconnectTimeout = 5 * time.Second
	companionMoveTimeout       = 5 * time.Second
	defaultIdleGraceNoUI       = 15 * time.Second
	defaultIdleGraceWithUI     = 45 * time.Second
	companionAwayMessage       = "TS3StreamBridge Companion"
	companionMetaData          = "ts3streambridge_companion=1"
)

var (
	// ErrNotTS6Server is returned when attempting to connect companion on a server without STREAM_P2P.
	ErrNotTS6Server = errors.New("session: server does not advertise STREAM_P2P")
	// ErrNoServerTarget is returned when TS3 is not connected to a server.
	ErrNoServerTarget = errors.New("session: no TS3 server connection active")
	// ErrNotWatching is returned when sending answer/candidate for an unknown watch stream.
	ErrNotWatching = errors.New("session: not watching stream")
)

// watchHandle abstracts *stream.View for deterministic unit testing of signaling ordering.
type watchHandle interface {
	Offer() string
	Answer(ctx context.Context, sdp string, opts stream.SignalOptions) error
	SendCandidate(ctx context.Context, c stream.IceCandidate, opts stream.SignalOptions) error
	Leave(ctx context.Context) error
	OnCandidate(handler func(stream.IceCandidate)) func()
	OnClosed(handler func(stream.PeerClosedEvent)) func()
}

type activeWatch struct {
	streamID string
	handle   watchHandle

	// sendMu serializes wire signaling calls on handle so Answer always goes out
	// before any flushed or subsequent ICE candidates.
	sendMu sync.Mutex

	mu                sync.Mutex
	answerSent        bool
	flushed           bool
	pendingCandidates []stream.IceCandidate
}

// SendAnswer sends the viewer SDP answer first, then flushes any ICE candidates
// that were buffered before or during the Answer call, preserving strict TS6 ordering.
func (w *activeWatch) SendAnswer(ctx context.Context, answerSDP string) error {
	w.sendMu.Lock()
	defer w.sendMu.Unlock()

	if err := w.handle.Answer(ctx, answerSDP, stream.SignalOptions{}); err != nil {
		return err
	}

	w.mu.Lock()
	w.answerSent = true
	w.mu.Unlock()

	for {
		w.mu.Lock()
		if len(w.pendingCandidates) == 0 {
			w.flushed = true
			w.mu.Unlock()
			return nil
		}
		batch := w.pendingCandidates
		w.pendingCandidates = nil
		w.mu.Unlock()

		for _, c := range batch {
			if err := w.handle.SendCandidate(ctx, c, stream.SignalOptions{}); err != nil {
				return err
			}
		}
	}
}

// SendCandidate buffers the candidate until the viewer's SDP answer has been sent
// and flushed, then relays candidates in order via streamsignaling.
func (w *activeWatch) SendCandidate(ctx context.Context, c stream.IceCandidate) error {
	w.mu.Lock()
	if !w.flushed {
		w.pendingCandidates = append(w.pendingCandidates, c)
		w.mu.Unlock()
		return nil
	}
	w.mu.Unlock()

	w.sendMu.Lock()
	defer w.sendMu.Unlock()
	return w.handle.SendCandidate(ctx, c, stream.SignalOptions{})
}

// WatchCallbacks delivers remote publisher signaling and closure events to the UI layer.
type WatchCallbacks struct {
	OnCandidate func(streamID string, cand stream.IceCandidate)
	OnClosed    func(streamID string, cause string, reason uint32)
}

// PublishHooks provides clean extension points for the Phase 4 publisher module.
type PublishHooks struct {
	OnCompanionConnected    func(c *client.Client, s *stream.Streams)
	OnCompanionDisconnected func()
	OnStopRequested         func(ctx context.Context) error
}

// trackedStream stores server-reported stream info alongside locally maintained viewer count.
type trackedStream struct {
	info    stream.Info
	viewers int
}

// peerAnnouncedStream stores zero-slot TS3<->TS3 stream discovery metadata announced via
// sendPluginCommand, associating a Companion's stream ID with the real TS3 user.
type peerAnnouncedStream struct {
	StreamID      string
	RealCLID      uint16
	RealUID       string
	RealNick      string
	CompanionCLID uint16
	ChannelID     uint64
	Source        string
	Audio         bool
	Name          string
}

// serverTarget holds the active TS3 server connection details reported by the plugin (or CLI).
type serverTarget struct {
	connected       bool
	handlerID       uint64
	host            string
	port            uint16
	serverPassword  string
	serverUID       string
	serverName      string
	serverVersion   string
	streamP2P       bool
	selfCLID        uint16
	selfUID         string
	selfNick        string
	channelID       uint64
	channelName     string
	channelPath     string
	channelPassword string
}

// Manager coordinates the TS6 companion client, stream discovery, channel sync,
// WebRTC watch signaling bridge, and state broadcasts.
type Manager struct {
	configDir string
	logger    *slog.Logger

	// connMu serializes companion connect/disconnect transitions.
	connMu sync.Mutex

	mu sync.RWMutex

	cfg         config.Config
	target      serverTarget
	lastErr     string
	lastErrKind ErrorKind

	targetGen      uint64
	autoConnActive bool
	autoConnCancel context.CancelFunc

	// On-demand lifecycle tracking: debounced auto-disconnect prevents slot leaks
	// while avoiding rapid connect/disconnect thrashing between sessions.
	uiClientCount       int
	activeOps           int
	panelDiscoveryTried bool
	idleGraceNoUI       time.Duration
	idleGraceWithUI     time.Duration
	idleTimer           *time.Timer
	idleTimerGen        uint64

	// Optional hook used exclusively by unit tests to simulate Companion connect/disconnect.
	testConnectHook    func(ctx context.Context) error
	testDisconnectHook func(ctx context.Context) error

	ts3ClientsByCLID map[uint16]ipc.ClientInfo
	ts3ClientsByUID  map[string]ipc.ClientInfo

	client  *client.Client
	streams *stream.Streams
	offs    []func()

	companionConnected bool
	companionCLID      uint16
	companionNick      string
	publishingStreamID string

	tracked     map[stream.ID]*trackedStream
	peerStreams map[string]*peerAnnouncedStream
	watches     map[string]*activeWatch

	stateListeners []func(ipc.StateUpdateMsg)
	notifyListener func(ipc.NotifyUserMsg)
	watchCallbacks WatchCallbacks
	publishHooks   PublishHooks
}

// NewManager creates a new session Manager backed by configDir for config and identity storage.
func NewManager(configDir string, cfg config.Config, logger *slog.Logger) *Manager {
	if logger == nil {
		logger = slog.New(slog.DiscardHandler)
	}
	return &Manager{
		configDir:        configDir,
		logger:           logger,
		cfg:              config.Normalize(cfg),
		idleGraceNoUI:    defaultIdleGraceNoUI,
		idleGraceWithUI:  defaultIdleGraceWithUI,
		ts3ClientsByCLID: make(map[uint16]ipc.ClientInfo),
		ts3ClientsByUID:  make(map[string]ipc.ClientInfo),
		tracked:          make(map[stream.ID]*trackedStream),
		peerStreams:      make(map[string]*peerAnnouncedStream),
		watches:          make(map[string]*activeWatch),
	}
}

// OnStateChange registers a subscriber called whenever the companion or stream state changes.
func (m *Manager) OnStateChange(fn func(ipc.StateUpdateMsg)) {
	if fn == nil {
		return
	}
	m.mu.Lock()
	m.stateListeners = append(m.stateListeners, fn)
	m.mu.Unlock()
}

// OnNotify registers a callback for user-facing notifications (e.g., stream started/stopped).
func (m *Manager) OnNotify(fn func(ipc.NotifyUserMsg)) {
	m.mu.Lock()
	m.notifyListener = fn
	m.mu.Unlock()
}

// SetWatchCallbacks configures callbacks for incoming publisher ICE candidates and peer closes.
func (m *Manager) SetWatchCallbacks(cb WatchCallbacks) {
	m.mu.Lock()
	m.watchCallbacks = cb
	m.mu.Unlock()
}

// SetPublishHooks registers Phase 4 publisher lifecycle hooks.
func (m *Manager) SetPublishHooks(hooks PublishHooks) {
	m.mu.Lock()
	m.publishHooks = hooks
	m.mu.Unlock()
}

// SetPublishingStreamID records the currently published stream ID, updates on-demand
// idle timers, and broadcasts state.
func (m *Manager) SetPublishingStreamID(streamID string) {
	m.mu.Lock()
	m.publishingStreamID = streamID
	if streamID != "" {
		m.cancelIdleDisconnectLocked()
	} else {
		m.scheduleIdleDisconnectLocked()
	}
	m.mu.Unlock()
	m.broadcastState()
}

// BeginActivity marks an in-flight streaming operation (e.g. StartWatch or Publisher.Start)
// so the on-demand idle timer cannot disconnect the companion mid-handshake.
// Callers MUST invoke the returned release function (e.g. via defer).
func (m *Manager) BeginActivity() func() {
	m.mu.Lock()
	m.activeOps++
	m.cancelIdleDisconnectLocked()
	m.mu.Unlock()

	var once sync.Once
	return func() {
		once.Do(func() {
			m.mu.Lock()
			if m.activeOps > 0 {
				m.activeOps--
			}
			m.scheduleIdleDisconnectLocked()
			m.mu.Unlock()
		})
	}
}

// AddUIClient increments the active UI WebSocket client count safely (serialized under m.mu).
// In on_demand mode, transitioning 0 -> 1 triggers a single non-blocking stream discovery connect
// unless autoDiscover is false (e.g. direct watch/start mode which initiates its own connect).
func (m *Manager) AddUIClient(autoDiscover bool) {
	m.mu.Lock()
	prev := m.uiClientCount
	m.uiClientCount++
	shouldDiscover := autoDiscover && prev == 0 &&
		m.cfg.ConnectionMode == config.ModeOnDemand &&
		m.target.connected && m.target.streamP2P && m.target.host != "" &&
		!m.companionConnected && !m.panelDiscoveryTried
	if shouldDiscover {
		m.panelDiscoveryTried = true
	}
	gen := m.targetGen
	if m.companionConnected {
		m.scheduleIdleDisconnectLocked()
	}
	m.mu.Unlock()

	if shouldDiscover {
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), companionConnectTimeout)
			defer cancel()
			m.mu.RLock()
			valid := m.targetGen == gen && m.target.connected && m.uiClientCount > 0 && !m.companionConnected
			m.mu.RUnlock()
			if !valid {
				return
			}
			if err := m.RefreshStreams(ctx); err != nil {
				m.logger.Info("on-demand panel stream discovery did not connect", "err", err)
			}
		}()
	}
}

// RemoveUIClient decrements the active UI WebSocket client count safely and returns
// the remaining number of open UI clients.
func (m *Manager) RemoveUIClient() int {
	m.mu.Lock()
	if m.uiClientCount > 0 {
		m.uiClientCount--
	}
	rem := m.uiClientCount
	if rem == 0 {
		m.panelDiscoveryTried = false
	}
	if m.companionConnected {
		m.scheduleIdleDisconnectLocked()
	}
	m.mu.Unlock()
	return rem
}

// SetUIClientCount sets the UI client count directly (retained for deterministic tests).
func (m *Manager) SetUIClientCount(count int) {
	if count < 0 {
		count = 0
	}
	m.mu.Lock()
	prev := m.uiClientCount
	m.uiClientCount = count
	shouldDiscover := prev == 0 && count > 0 &&
		m.cfg.ConnectionMode == config.ModeOnDemand &&
		m.target.connected && m.target.streamP2P && m.target.host != "" &&
		!m.companionConnected && !m.panelDiscoveryTried
	if shouldDiscover {
		m.panelDiscoveryTried = true
	}
	if count == 0 {
		m.panelDiscoveryTried = false
	}
	gen := m.targetGen
	if m.companionConnected {
		m.scheduleIdleDisconnectLocked()
	}
	m.mu.Unlock()

	if shouldDiscover {
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), companionConnectTimeout)
			defer cancel()
			m.mu.RLock()
			valid := m.targetGen == gen && m.target.connected && m.uiClientCount > 0 && !m.companionConnected
			m.mu.RUnlock()
			if !valid {
				return
			}
			if err := m.RefreshStreams(ctx); err != nil {
				m.logger.Info("on-demand panel stream discovery did not connect", "err", err)
			}
		}()
	}
}

func (m *Manager) cancelIdleDisconnectLocked() {
	m.idleTimerGen++
	if m.idleTimer != nil {
		m.idleTimer.Stop()
		m.idleTimer = nil
	}
}

// scheduleIdleDisconnectLocked arms (or cancels) the debounced auto-disconnect timer
// when ConnectionMode == ModeOnDemand. Must be called with m.mu held.
func (m *Manager) scheduleIdleDisconnectLocked() {
	m.cancelIdleDisconnectLocked()
	if m.cfg.ConnectionMode != config.ModeOnDemand || !m.companionConnected {
		return
	}
	// Never idle-disconnect while publishing, watching, or running an in-flight start/watch op.
	if m.publishingStreamID != "" || len(m.watches) > 0 || m.activeOps > 0 {
		return
	}

	delay := m.idleGraceNoUI
	if m.uiClientCount > 0 {
		delay = m.idleGraceWithUI
	}
	if delay <= 0 {
		delay = 50 * time.Millisecond
	}

	timerGen := m.idleTimerGen
	targetGen := m.targetGen
	m.idleTimer = time.AfterFunc(delay, func() {
		ctx, cancel := context.WithTimeout(context.Background(), companionDisconnectTimeout)
		defer cancel()
		m.disconnectIfIdle(ctx, timerGen, targetGen)
	})
}

// disconnectIfIdle atomically re-verifies idle preconditions under connMu + mu before
// tearing down the companion, eliminating TOCTOU races and AB-BA deadlocks with Publisher.opMu.
func (m *Manager) disconnectIfIdle(ctx context.Context, timerGen, targetGen uint64) {
	m.connMu.Lock()

	m.mu.Lock()
	stillIdle := m.idleTimerGen == timerGen &&
		m.targetGen == targetGen &&
		m.cfg.ConnectionMode == config.ModeOnDemand &&
		m.companionConnected &&
		m.publishingStreamID == "" &&
		len(m.watches) == 0 &&
		m.activeOps == 0
	if !stillIdle {
		m.mu.Unlock()
		m.connMu.Unlock()
		return
	}

	m.idleTimer = nil
	c := m.client
	s := m.streams
	offs := m.offs
	testDisc := m.testDisconnectHook

	m.client = nil
	m.streams = nil
	m.offs = nil
	m.companionConnected = false
	m.companionCLID = 0
	m.companionNick = ""
	m.tracked = make(map[stream.ID]*trackedStream)
	m.mu.Unlock()

	m.logger.Info("auto-disconnecting idle on-demand companion to free server slot")

	for _, off := range offs {
		off()
	}
	if testDisc != nil {
		_ = testDisc(ctx)
	}
	if s != nil {
		_ = s.Close(ctx)
	}
	if c != nil {
		_ = c.DisconnectWithMessage(ctx, "TS3StreamBridge companion idle")
	}
	m.connMu.Unlock()

	m.broadcastState()
}

// Streams returns the active *stream.Streams handle (nil if companion is disconnected).
func (m *Manager) Streams() *stream.Streams {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.streams
}

// Client returns the active *client.Client handle (nil if companion is disconnected).
func (m *Manager) Client() *client.Client {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.client
}

// Config returns a copy of the active configuration.
func (m *Manager) Config() config.Config {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.cfg
}

// UpdateConfig validates, persists (when configDir is set), and applies a new configuration.
func (m *Manager) UpdateConfig(cfg config.Config) error {
	norm := config.Normalize(cfg)
	if m.configDir != "" {
		if err := config.Save(m.configDir, norm); err != nil {
			return err
		}
	}

	m.mu.Lock()
	m.cfg = norm
	shouldConnect := norm.ConnectionMode == config.ModeAlwaysSync &&
		m.target.connected && m.target.streamP2P && m.target.host != "" && !m.companionConnected
	if norm.ConnectionMode == config.ModeOnDemand {
		m.scheduleIdleDisconnectLocked()
	} else {
		m.cancelIdleDisconnectLocked()
	}
	m.mu.Unlock()

	m.broadcastState()

	if shouldConnect {
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), companionConnectTimeout)
			defer cancel()
			if err := m.ConnectCompanion(ctx); err != nil {
				m.logger.Warn("auto-connect companion after config update failed", "err", err)
			}
		}()
	}
	return nil
}

// OnServerConnected updates TS3 server metadata and auto-connects the companion if
// stream_p2p is supported and connection_mode == "always_sync".
func (m *Manager) OnServerConnected(msg ipc.ServerConnectedMsg) {
	streamP2P := msg.StreamP2P || hasStreamP2PExtension(msg.CapabilityExtensions)
	port := msg.Port
	if port == 0 {
		port = 9987
	}
	host := strings.TrimSpace(msg.Host)

	var (
		prevCancel        context.CancelFunc
		hadCompanion      bool
		shouldAutoConnect bool
		autoCtx           context.Context
		gen               uint64
		mode              string
	)

	m.mu.Lock()
	sameTarget := m.target.connected && m.target.handlerID == msg.HandlerID &&
		strings.EqualFold(m.target.host, host) && m.target.port == port &&
		m.target.streamP2P == streamP2P && m.target.serverPassword == msg.ServerPassword
	if sameTarget {
		// Same server tab already registered (whether idle, dialing, or connected):
		// refresh metadata without bumping targetGen or re-triggering failed connects.
		m.target.channelID = msg.ChannelID
		m.target.channelName = msg.ChannelName
		m.target.channelPath = msg.ChannelPath
		m.target.channelPassword = msg.ChannelPassword
		m.target.selfCLID = msg.SelfCLID
		m.target.selfUID = msg.SelfUID
		m.target.selfNick = msg.SelfNick
		m.replaceTS3ClientsLocked(msg.Clients)
		m.mu.Unlock()
		m.broadcastState()
		return
	}

	prevCancel = m.autoConnCancel
	m.autoConnCancel = nil
	m.autoConnActive = false
	m.cancelIdleDisconnectLocked()
	m.panelDiscoveryTried = false
	m.targetGen++
	gen = m.targetGen
	hadCompanion = m.client != nil || m.companionConnected

	m.target = serverTarget{
		connected:       true,
		handlerID:       msg.HandlerID,
		host:            host,
		port:            port,
		serverPassword:  msg.ServerPassword,
		serverUID:       msg.ServerUID,
		serverName:      msg.ServerName,
		serverVersion:   msg.ServerVersion,
		streamP2P:       streamP2P,
		selfCLID:        msg.SelfCLID,
		selfUID:         msg.SelfUID,
		selfNick:        msg.SelfNick,
		channelID:       msg.ChannelID,
		channelName:     msg.ChannelName,
		channelPath:     msg.ChannelPath,
		channelPassword: msg.ChannelPassword,
	}
	m.lastErr = ""
	m.lastErrKind = ErrKindNone
	m.peerStreams = make(map[string]*peerAnnouncedStream)
	m.replaceTS3ClientsLocked(msg.Clients)
	mode = m.cfg.ConnectionMode
	shouldAutoConnect = streamP2P && host != "" && mode == config.ModeAlwaysSync
	if shouldAutoConnect {
		var autoCancel context.CancelFunc
		autoCtx, autoCancel = context.WithCancel(context.Background())
		m.autoConnCancel = autoCancel
		m.autoConnActive = true
	}
	m.mu.Unlock()

	if prevCancel != nil {
		prevCancel()
	}

	// If switching from another server, disconnect the previous companion before dialing the new one.
	if hadCompanion {
		ctx, cancel := context.WithTimeout(context.Background(), companionDisconnectTimeout)
		_ = m.DisconnectCompanion(ctx)
		cancel()
	}

	m.logger.Info("TS3 server connected",
		"handler_id", msg.HandlerID,
		"host", host,
		"port", port,
		"stream_p2p", streamP2P,
		"mode", mode,
	)

	m.broadcastState()

	if shouldAutoConnect {
		go m.autoConnectWithCloneRetry(autoCtx, gen)
	}
}

func (m *Manager) autoConnectWithCloneRetry(ctx context.Context, gen uint64) {
	defer func() {
		m.mu.Lock()
		if m.targetGen == gen {
			m.autoConnActive = false
			m.autoConnCancel = nil
		}
		m.mu.Unlock()
	}()

	backoffs := []time.Duration{0, 6 * time.Second, 10 * time.Second, 15 * time.Second}
	for attempt, delay := range backoffs {
		if delay > 0 {
			timer := time.NewTimer(delay)
			select {
			case <-ctx.Done():
				timer.Stop()
				return
			case <-timer.C:
			}
			m.mu.RLock()
			stillValid := m.targetGen == gen && m.target.connected &&
				!m.companionConnected && m.cfg.ConnectionMode == config.ModeAlwaysSync
			m.mu.RUnlock()
			if !stillValid {
				return
			}
		}

		dialCtx, cancel := context.WithTimeout(ctx, companionConnectTimeout)
		err := m.ConnectCompanion(dialCtx)
		cancel()
		if err == nil || ctx.Err() != nil {
			return
		}
		m.logger.Warn("companion auto-connect failed", "attempt", attempt+1, "err", err)
		// Retry ONLY on transient clone-limit error (code 521) with bounded backoff;
		// NEVER retry on server_full, auth, permissions, or timeout errors.
		cerr := ClassifyConnectError(err)
		if cerr == nil || !cerr.Retryable {
			return
		}
	}
}

// OnServerDisconnected clears the TS3 server state and disconnects any active companion session.
func (m *Manager) OnServerDisconnected(handlerID uint64) {
	m.mu.Lock()
	if m.target.connected && handlerID != 0 && m.target.handlerID != 0 && m.target.handlerID != handlerID {
		m.mu.Unlock()
		return
	}
	prevCancel := m.autoConnCancel
	m.autoConnCancel = nil
	m.autoConnActive = false
	m.cancelIdleDisconnectLocked()
	m.panelDiscoveryTried = false
	m.targetGen++
	m.target = serverTarget{}
	m.ts3ClientsByCLID = make(map[uint16]ipc.ClientInfo)
	m.ts3ClientsByUID = make(map[string]ipc.ClientInfo)
	m.peerStreams = make(map[string]*peerAnnouncedStream)
	m.lastErr = ""
	m.lastErrKind = ErrKindNone
	m.mu.Unlock()

	if prevCancel != nil {
		prevCancel()
	}

	ctx, cancel := context.WithTimeout(context.Background(), companionDisconnectTimeout)
	defer cancel()
	_ = m.DisconnectCompanion(ctx)
	m.broadcastState()
}

// OnChannelChanged updates TS3's current channel, leaves all watched streams (matching
// official TS6 client behavior), and moves the companion if AutoFollowChannel is enabled.
func (m *Manager) OnChannelChanged(msg ipc.ChannelChangedMsg) {
	m.mu.Lock()
	if m.target.connected && msg.HandlerID != 0 && m.target.handlerID != 0 && m.target.handlerID != msg.HandlerID {
		m.mu.Unlock()
		return
	}
	m.target.channelID = msg.ChannelID
	m.target.channelName = msg.ChannelName
	m.target.channelPath = msg.ChannelPath
	m.target.channelPassword = msg.ChannelPassword
	m.panelDiscoveryTried = false

	autoFollow := m.cfg.AutoFollowChannel
	c := m.client
	connected := m.companionConnected
	watchIDs := make([]string, 0, len(m.watches))
	for id := range m.watches {
		watchIDs = append(watchIDs, id)
	}
	m.mu.Unlock()

	// Official TS6 client automatically leaves watched streams on channel switch.
	if len(watchIDs) > 0 {
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), companionDisconnectTimeout)
			defer cancel()
			for _, id := range watchIDs {
				_ = m.LeaveWatch(ctx, id)
			}
		}()
	}

	if connected && c != nil && autoFollow && msg.ChannelID != 0 {
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), companionMoveTimeout)
			defer cancel()
			m.moveCompanionToChannel(ctx, c, msg.ChannelID, msg.ChannelPassword)
		}()
	}
}

// SetLocalStreamNotifications updates and persists the local TS3 start/stop notification toggle.
func (m *Manager) SetLocalStreamNotifications(enabled bool) error {
	cfg := m.Config()
	cfg.LocalStreamNotifications = enabled
	return m.UpdateConfig(cfg)
}

// OnPeerStream records or clears a zero-slot TS3<->TS3 stream announcement received via
// sendPluginCommand, binding the stream to the real TS3 user even while Companion is idle.
func (m *Manager) OnPeerStream(msg ipc.PeerStreamMsg) {
	streamID := strings.TrimSpace(msg.StreamID)
	if streamID == "" {
		return
	}
	m.mu.Lock()
	if m.target.connected && msg.HandlerID != 0 && m.target.handlerID != 0 && m.target.handlerID != msg.HandlerID {
		m.mu.Unlock()
		return
	}
	if !msg.Active {
		delete(m.peerStreams, streamID)
		m.mu.Unlock()
		m.broadcastState()
		return
	}
	src := strings.TrimSpace(msg.Source)
	if src == "" {
		src = "screen"
	}
	name := strings.TrimSpace(msg.Name)
	if name == "" {
		name = "Stream"
	}
	realNick := strings.TrimSpace(msg.RealNick)
	realUID := strings.TrimSpace(msg.RealUID)
	chID := msg.ChannelID
	if ts3Cl, ok := m.ts3ClientsByCLID[msg.RealCLID]; ok {
		if realNick == "" {
			realNick = ts3Cl.Nick
		}
		if realUID == "" {
			realUID = ts3Cl.UID
		}
		if chID == 0 {
			chID = ts3Cl.ChannelID
		}
	}
	m.peerStreams[streamID] = &peerAnnouncedStream{
		StreamID:      streamID,
		RealCLID:      msg.RealCLID,
		RealUID:       realUID,
		RealNick:      realNick,
		CompanionCLID: msg.CompanionCLID,
		ChannelID:     chID,
		Source:        src,
		Audio:         msg.Audio,
		Name:          name,
	}
	m.mu.Unlock()
	m.broadcastState()
}

// OnClientsSnapshot refreshes the TS3 client roster used to enrich stream owner metadata.
func (m *Manager) OnClientsSnapshot(msg ipc.ClientsSnapshotMsg) {
	m.mu.Lock()
	if m.target.connected && msg.HandlerID != 0 && m.target.handlerID != 0 && m.target.handlerID != msg.HandlerID {
		m.mu.Unlock()
		return
	}
	m.replaceTS3ClientsLocked(msg.Clients)
	hasStreams := len(m.tracked) > 0 || len(m.peerStreams) > 0
	m.mu.Unlock()

	if hasStreams {
		m.broadcastState()
	}
}

func (m *Manager) replaceTS3ClientsLocked(clients []ipc.ClientInfo) {
	byCLID := make(map[uint16]ipc.ClientInfo, len(clients))
	byUID := make(map[string]ipc.ClientInfo, len(clients))
	for _, cl := range clients {
		if cl.CLID != 0 {
			byCLID[cl.CLID] = cl
		}
		if cl.UID != "" {
			byUID[cl.UID] = cl
		}
	}
	m.ts3ClientsByCLID = byCLID
	m.ts3ClientsByUID = byUID
}

// EnsureConnected connects the companion if not already connected (used by on_demand mode,
// watch requests, refresh, and publishing).
func (m *Manager) EnsureConnected(ctx context.Context) error {
	m.mu.RLock()
	if m.companionConnected && ((m.client != nil && m.streams != nil) || m.testConnectHook != nil) {
		m.mu.RUnlock()
		return nil
	}
	m.mu.RUnlock()
	return m.ConnectCompanion(ctx)
}

// ConnectCompanion establishes the silenced TS6 companion client session, subscribes
// to all channels, syncs to TS3's channel, and begins stream discovery.
func (m *Manager) ConnectCompanion(ctx context.Context) error {
	m.connMu.Lock()
	defer m.connMu.Unlock()

	m.mu.RLock()
	if m.companionConnected && ((m.client != nil && m.streams != nil) || m.testConnectHook != nil) {
		m.mu.RUnlock()
		return nil
	}
	gen := m.targetGen
	target := m.target
	cfg := m.cfg
	testHook := m.testConnectHook
	m.mu.RUnlock()

	if !target.connected || target.host == "" {
		return ErrNoServerTarget
	}
	if !target.streamP2P {
		return ErrNotTS6Server
	}

	if testHook != nil {
		if err := testHook(ctx); err != nil {
			cerr := ClassifyConnectError(err)
			m.setClassifiedError(cerr, target.handlerID)
			return cerr
		}
		m.mu.Lock()
		m.companionConnected = true
		m.companionNick = ClampNickname(target.selfNick, cfg.NicknameSuffix)
		m.lastErr = ""
		m.lastErrKind = ErrKindNone
		m.scheduleIdleDisconnectLocked()
		m.mu.Unlock()
		m.broadcastState()
		return nil
	}

	var id *identity.Identity
	var err error
	if m.configDir != "" {
		id, err = config.LoadOrCreateIdentity(ctx, m.configDir, DefaultMinIdentityLevel)
	} else {
		id, err = identity.Generate(ctx, DefaultMinIdentityLevel)
	}
	if err != nil {
		cerr := ClassifyConnectError(fmt.Errorf("identity error: %w", err))
		m.setClassifiedError(cerr, target.handlerID)
		return cerr
	}

	addr := formatHostPort(target.host, target.port)
	nick := ClampNickname(target.selfNick, cfg.NicknameSuffix)

	c, s, err := m.connectWithIdentityUpgrade(ctx, id, addr, nick, target)
	if err != nil {
		cerr := ClassifyConnectError(err)
		m.logger.Warn("companion connect failed",
			"kind", cerr.Kind,
			"retryable", cerr.Retryable,
			"user_msg", cerr.UserMessage,
			"cause", err,
		)
		m.setClassifiedError(cerr, target.handlerID)
		return cerr
	}

	// Immediately silence voice & hardware so the companion never interferes with TS3 audio.
	tVal, fVal := true, false
	awayMsg := companionAwayMessage
	if err := c.UpdateClient(ctx, teamspeak.ClientUpdateOptions{
		IsInputMuted:      &tVal,
		IsOutputMuted:     &tVal,
		HasInputHardware:  &fVal,
		HasOutputHardware: &fVal,
		IsAway:            &tVal,
		AwayMessage:       &awayMsg,
	}); err != nil {
		m.logger.Warn("companion UpdateClient failed", "err", err)
	}

	if err := c.WaitView(ctx); err != nil {
		m.logger.Warn("companion WaitView failed", "err", err)
	}
	if err := c.SubscribeAllChannels(ctx); err != nil {
		m.logger.Warn("companion SubscribeAllChannels failed", "err", err)
	}

	if target.channelID != 0 {
		m.moveCompanionToChannel(ctx, c, target.channelID, target.channelPassword)
	}

	// Register stream and disconnect event handlers.
	var offs []func()
	offs = append(offs,
		s.OnStarted(func(info stream.Info) { m.onStreamStarted(info) }),
		s.OnUpdated(func(info stream.Info) { m.onStreamUpdated(info) }),
		s.OnStopped(func(ev stream.StoppedEvent) { m.onStreamStopped(ev) }),
		s.OnViewerJoined(func(ev stream.ViewerEvent) { m.onViewerDelta(ev, +1) }),
		s.OnViewerLeft(func(ev stream.ViewerEvent) { m.onViewerDelta(ev, -1) }),
		s.OnError(func(err error) { m.logger.Warn("ts6 stream error", "err", err) }),
		s.OnWarning(func(w stream.WarningEvent) {
			m.logger.Warn("ts6 stream warning", "code", w.Code, "stream_id", w.StreamID, "msg", w.Message)
		}),
		c.OnDisconnected(func(ev client.DisconnectedEvent) { m.onCompanionDisconnected(c, ev) }),
	)

	// Seed any streams already discovered during WaitView/SubscribeAllChannels.
	initial := s.List()

	m.mu.Lock()
	if ctx.Err() != nil || m.targetGen != gen || !m.target.connected || c.Status() != client.StatusConnected {
		m.mu.Unlock()
		for _, off := range offs {
			off()
		}
		discCtx, discCancel := context.WithTimeout(context.Background(), 2*time.Second)
		_ = s.Close(discCtx)
		_ = c.DisconnectWithMessage(discCtx, "TS3StreamBridge target changed")
		discCancel()
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return context.Canceled
	}
	m.client = c
	m.streams = s
	m.offs = offs
	m.companionConnected = true
	m.companionCLID = uint16(c.ClientID())
	m.companionNick = nick
	m.lastErr = ""
	m.lastErrKind = ErrKindNone
	m.tracked = make(map[stream.ID]*trackedStream, len(initial))
	for _, info := range initial {
		v := 0
		if info.Viewers != nil {
			v = *info.Viewers
		}
		m.tracked[info.ID] = &trackedStream{info: info, viewers: v}
	}
	m.scheduleIdleDisconnectLocked()
	hooks := m.publishHooks
	m.mu.Unlock()

	m.logger.Info("TS6 companion connected",
		"addr", addr,
		"clid", c.ClientID(),
		"nick", nick,
		"stream_p2p", s.Supported(),
		"initial_streams", len(initial),
	)

	if hooks.OnCompanionConnected != nil {
		hooks.OnCompanionConnected(c, s)
	}

	m.broadcastState()
	return nil
}

func (m *Manager) connectWithIdentityUpgrade(
	ctx context.Context,
	id *identity.Identity,
	addr, nick string,
	target serverTarget,
) (*client.Client, *stream.Streams, error) {
	c, s, err := m.dialCompanionOnce(ctx, id, addr, nick, target)
	if err == nil {
		return c, s, nil
	}

	targetLevel, shouldUpgrade := neededIdentityUpgradeLevel(err, id.SecurityLevel())
	if !shouldUpgrade {
		return nil, nil, err
	}

	m.logger.Info("server requires higher identity security level; upgrading identity",
		"current_level", id.SecurityLevel(),
		"target_level", targetLevel,
	)

	var upgraded *identity.Identity
	var upErr error
	if m.configDir != "" {
		upgraded, upErr = config.UpgradeIdentity(ctx, m.configDir, targetLevel)
	} else {
		upgraded, upErr = id.UpgradeToLevel(ctx, targetLevel)
	}
	if upErr != nil {
		return nil, nil, fmt.Errorf("session: upgrade identity to level %d: %w", targetLevel, upErr)
	}

	return m.dialCompanionOnce(ctx, upgraded, addr, nick, target)
}

func (m *Manager) dialCompanionOnce(
	ctx context.Context,
	id *identity.Identity,
	addr, nick string,
	target serverTarget,
) (*client.Client, *stream.Streams, error) {
	opts := []client.Option{
		client.WithLogger(m.logger.With("component", "ts6-client")),
		client.WithMetaData(companionMetaData),
	}
	if target.serverPassword != "" {
		opts = append(opts, client.WithServerPassword(target.serverPassword))
	}
	if target.channelPath != "" {
		opts = append(opts, client.WithDefaultChannel(target.channelPath))
		if target.channelPassword != "" {
			opts = append(opts, client.WithDefaultChannelPassword(target.channelPassword))
		}
	}

	c, err := client.New(id, addr, nick, opts...)
	if err != nil {
		return nil, nil, fmt.Errorf("session: client.New: %w", err)
	}
	s := stream.New(c, stream.Options{
		Logger: m.logger.With("component", "ts6-stream"),
	})

	if err := c.Connect(ctx); err != nil {
		closeCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		_ = s.Close(closeCtx)
		cancel()
		return nil, nil, fmt.Errorf("session: connect %s: %w", addr, err)
	}
	return c, s, nil
}

// DisconnectCompanion cleanly stops any published stream, closes all active watches,
// and disconnects the companion. PublishHooks are strictly invoked OUTSIDE m.connMu
// to preserve lock order (Publisher.opMu -> Manager.connMu) and prevent AB-BA deadlocks.
func (m *Manager) DisconnectCompanion(ctx context.Context) error {
	m.mu.RLock()
	onStopRequested := m.publishHooks.OnStopRequested
	m.mu.RUnlock()

	var errs []error
	if onStopRequested != nil {
		if err := onStopRequested(ctx); err != nil {
			errs = append(errs, err)
		}
	}

	m.connMu.Lock()

	m.mu.Lock()
	m.cancelIdleDisconnectLocked()
	c := m.client
	s := m.streams
	offs := m.offs
	onCompanionDisc := m.publishHooks.OnCompanionDisconnected
	watches := m.watches
	testDisc := m.testDisconnectHook

	m.client = nil
	m.streams = nil
	m.offs = nil
	m.companionConnected = false
	m.companionCLID = 0
	m.companionNick = ""
	m.publishingStreamID = ""
	m.tracked = make(map[stream.ID]*trackedStream)
	m.watches = make(map[string]*activeWatch)
	m.mu.Unlock()

	for _, off := range offs {
		off()
	}

	if testDisc != nil {
		if err := testDisc(ctx); err != nil {
			errs = append(errs, err)
		}
	}

	for _, w := range watches {
		_ = w.handle.Leave(ctx)
	}
	if s != nil {
		if err := s.Close(ctx); err != nil {
			errs = append(errs, err)
		}
	}
	if c != nil {
		if err := c.DisconnectWithMessage(ctx, "TS3StreamBridge companion disconnected"); err != nil {
			if !errors.Is(err, teamspeak.ErrNotConnected) {
				errs = append(errs, err)
			}
		}
	}

	m.connMu.Unlock()

	if onCompanionDisc != nil {
		onCompanionDisc()
	}

	m.broadcastState()
	return errors.Join(errs...)
}

// Close shuts down the session manager and disconnects any active companion cleanly.
func (m *Manager) Close(ctx context.Context) error {
	m.mu.Lock()
	prevCancel := m.autoConnCancel
	m.autoConnCancel = nil
	m.autoConnActive = false
	m.cancelIdleDisconnectLocked()
	m.targetGen++
	m.mu.Unlock()
	if prevCancel != nil {
		prevCancel()
	}
	return m.DisconnectCompanion(ctx)
}

func (m *Manager) moveCompanionToChannel(ctx context.Context, c *client.Client, channelID uint64, password string) {
	if c == nil || channelID == 0 {
		return
	}
	targetCID := teamspeak.ChannelID(channelID)
	if c.ChannelID() == targetCID {
		return
	}
	err := c.MoveClient(ctx, c.ClientID(), targetCID, teamspeak.ClientMoveOptions{Password: password})
	if err != nil && !errors.Is(err, errcode.ChannelAlreadyIn) {
		m.logger.Warn("companion MoveClient failed", "channel_id", channelID, "err", err)
	}
}

func (m *Manager) onCompanionDisconnected(c *client.Client, ev client.DisconnectedEvent) {
	m.mu.Lock()
	if m.client != c {
		m.mu.Unlock()
		return
	}
	m.cancelIdleDisconnectLocked()
	oldStreams := m.streams
	oldOffs := m.offs
	m.client = nil
	m.streams = nil
	m.offs = nil
	m.companionConnected = false
	m.companionCLID = 0
	m.companionNick = ""
	m.publishingStreamID = ""
	m.tracked = make(map[stream.ID]*trackedStream)
	oldWatches := m.watches
	m.watches = make(map[string]*activeWatch)
	cb := m.watchCallbacks
	hooks := m.publishHooks
	if ev.Err != nil {
		cerr := ClassifyConnectError(ev.Err)
		m.lastErr = cerr.UserMessage
		m.lastErrKind = cerr.Kind
	}
	m.mu.Unlock()

	for _, off := range oldOffs {
		off()
	}

	// Run stream teardown and publisher stop asynchronously so teamspeak-go's event loop never blocks.
	go func() {
		if oldStreams != nil {
			cctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			_ = oldStreams.Close(cctx)
			cancel()
		}
		if hooks.OnCompanionDisconnected != nil {
			hooks.OnCompanionDisconnected()
		}
	}()

	for id := range oldWatches {
		if cb.OnClosed != nil {
			cb.OnClosed(id, "disconnected", 0)
		}
	}
	m.broadcastState()
}

func (m *Manager) onStreamStarted(info stream.Info) {
	m.mu.Lock()
	v := 0
	if info.Viewers != nil {
		v = *info.Viewers
	}
	m.tracked[info.ID] = &trackedStream{info: info, viewers: v}
	m.mu.Unlock()
	m.broadcastState()
}

func (m *Manager) onStreamUpdated(info stream.Info) {
	m.mu.Lock()
	v := 0
	if info.Viewers != nil {
		v = *info.Viewers
	} else if existing, ok := m.tracked[info.ID]; ok {
		v = existing.viewers
	}
	m.tracked[info.ID] = &trackedStream{info: info, viewers: v}
	m.mu.Unlock()
	m.broadcastState()
}

func (m *Manager) onStreamStopped(ev stream.StoppedEvent) {
	m.mu.Lock()
	delete(m.tracked, ev.Info.ID)
	delete(m.peerStreams, string(ev.Info.ID))
	m.mu.Unlock()
	m.broadcastState()
}

func (m *Manager) onViewerDelta(ev stream.ViewerEvent, delta int) {
	m.mu.Lock()
	if tr, ok := m.tracked[ev.Info.ID]; ok {
		tr.info = ev.Info
		tr.viewers += delta
		if tr.viewers < 0 {
			tr.viewers = 0
		}
	}
	m.mu.Unlock()
	m.broadcastState()
}

// StartWatch ensures the companion is connected, requests to watch streamID, wires
// candidate & close handlers, and returns the publisher's SDP offer and stream metadata.
func (m *Manager) StartWatch(ctx context.Context, streamID string, message string) (string, ipc.StreamInfo, error) {
	if streamID == "" {
		return "", ipc.StreamInfo{}, errors.New("session: empty stream_id")
	}
	doneActivity := m.BeginActivity()
	defer doneActivity()

	if err := m.EnsureConnected(ctx); err != nil {
		return "", ipc.StreamInfo{}, err
	}

	// If already watching this stream, leave the previous view cleanly first.
	m.mu.RLock()
	_, already := m.watches[streamID]
	s := m.streams
	m.mu.RUnlock()
	if already {
		_ = m.LeaveWatch(ctx, streamID)
	}
	if s == nil {
		return "", ipc.StreamInfo{}, errors.New("session: companion streams unavailable")
	}

	// When a zero-slot peer stream is watched immediately after connecting the companion,
	// wait briefly for TS6 requeststreaminfo discovery to register streamID before Watch().
	if _, ok := s.Get(stream.ID(streamID)); !ok {
		waitDeadline := time.Now().Add(2500 * time.Millisecond)
		for time.Now().Before(waitDeadline) {
			if _, ok := s.Get(stream.ID(streamID)); ok {
				break
			}
			select {
			case <-time.After(100 * time.Millisecond):
			case <-ctx.Done():
				return "", ipc.StreamInfo{}, ctx.Err()
			}
		}
	}

	view, err := s.Watch(ctx, stream.ID(streamID), stream.WatchOptions{Message: message})
	if err != nil {
		return "", ipc.StreamInfo{}, err
	}

	return m.attachWatch(streamID, view)
}

func (m *Manager) attachWatch(streamID string, handle watchHandle) (string, ipc.StreamInfo, error) {
	aw := &activeWatch{
		streamID: streamID,
		handle:   handle,
	}

	m.mu.Lock()
	m.watches[streamID] = aw
	m.cancelIdleDisconnectLocked()
	var info ipc.StreamInfo
	if tr, ok := m.tracked[stream.ID(streamID)]; ok {
		info = m.enrichStreamLocked(tr.info, tr.viewers)
	} else {
		info = ipc.StreamInfo{ID: streamID, Watching: true}
	}
	m.mu.Unlock()

	handle.OnCandidate(func(cand stream.IceCandidate) {
		m.mu.RLock()
		cb := m.watchCallbacks.OnCandidate
		m.mu.RUnlock()
		if cb != nil {
			cb(streamID, cand)
		}
	})

	handle.OnClosed(func(ev stream.PeerClosedEvent) {
		m.mu.Lock()
		if cur, ok := m.watches[streamID]; ok && cur == aw {
			delete(m.watches, streamID)
		}
		m.scheduleIdleDisconnectLocked()
		cb := m.watchCallbacks.OnClosed
		m.mu.Unlock()

		m.broadcastState()
		if cb != nil {
			cb(streamID, mapPeerCause(ev.Cause), ev.Reason)
		}
	})

	m.broadcastState()
	return handle.Offer(), info, nil
}

// SendWatchAnswer relays the viewer's SDP answer to the publisher and flushes any
// ICE candidates buffered before the answer was sent.
func (m *Manager) SendWatchAnswer(ctx context.Context, streamID string, answerSDP string) error {
	m.mu.RLock()
	aw, ok := m.watches[streamID]
	m.mu.RUnlock()
	if !ok || aw == nil {
		return fmt.Errorf("%w: %s", ErrNotWatching, streamID)
	}
	return aw.SendAnswer(ctx, answerSDP)
}

// SendWatchCandidate relays a viewer ICE candidate to the publisher, buffering it
// automatically until SendWatchAnswer completes (strict TS6 answer-before-candidate order).
func (m *Manager) SendWatchCandidate(ctx context.Context, streamID string, cand stream.IceCandidate) error {
	m.mu.RLock()
	aw, ok := m.watches[streamID]
	m.mu.RUnlock()
	if !ok || aw == nil {
		return fmt.Errorf("%w: %s", ErrNotWatching, streamID)
	}
	return aw.SendCandidate(ctx, cand)
}

// LeaveWatch stops watching streamID and cleans up local tracking state.
func (m *Manager) LeaveWatch(ctx context.Context, streamID string) error {
	m.mu.Lock()
	aw, ok := m.watches[streamID]
	if ok {
		delete(m.watches, streamID)
	}
	m.scheduleIdleDisconnectLocked()
	m.mu.Unlock()

	if !ok || aw == nil {
		return nil
	}
	err := aw.handle.Leave(ctx)
	m.broadcastState()
	return err
}

// LeaveAllWatches leaves every active watched stream (e.g. when the viewer window is closed).
func (m *Manager) LeaveAllWatches(ctx context.Context) error {
	m.mu.Lock()
	if len(m.watches) == 0 {
		m.scheduleIdleDisconnectLocked()
		m.mu.Unlock()
		return nil
	}
	removed := make([]*activeWatch, 0, len(m.watches))
	for id, aw := range m.watches {
		removed = append(removed, aw)
		delete(m.watches, id)
	}
	m.scheduleIdleDisconnectLocked()
	m.mu.Unlock()

	var errs []error
	for _, aw := range removed {
		if aw != nil && aw.handle != nil {
			if err := aw.handle.Leave(ctx); err != nil {
				errs = append(errs, err)
			}
		}
	}
	m.broadcastState()
	return errors.Join(errs...)
}

// ResolveStreamForClient finds an active stream owned by the given TS3 client, preferring
// real-user association (RealCLID/RealUID/RealNick) before Companion CLID/UID/Nick.
func (m *Manager) ResolveStreamForClient(clid uint16, uid string, nick string) (ipc.StreamInfo, bool) {
	state := m.State()

	if clid != 0 {
		for _, st := range state.ActiveStreams {
			if st.RealCLID == clid || st.CLID == clid {
				return st, true
			}
		}
	}
	if uid != "" {
		for _, st := range state.ActiveStreams {
			if (st.RealUID != "" && st.RealUID == uid) || (st.OwnerUID != "" && st.OwnerUID == uid) {
				return st, true
			}
		}
	}
	if nick != "" {
		for _, st := range state.ActiveStreams {
			if (st.RealNick != "" && strings.EqualFold(st.RealNick, nick)) ||
				(st.OwnerNick != "" && strings.EqualFold(st.OwnerNick, nick)) {
				return st, true
			}
		}
	}
	return ipc.StreamInfo{}, false
}

// RefreshStreams ensures the companion is connected (in on_demand mode), updates
// the stream list, and schedules debounced idle disconnect if no stream is active.
func (m *Manager) RefreshStreams(ctx context.Context) error {
	if err := m.EnsureConnected(ctx); err != nil {
		return err
	}
	m.mu.RLock()
	s := m.streams
	m.mu.RUnlock()
	if s != nil {
		list := s.List()
		m.mu.Lock()
		for _, info := range list {
			v := 0
			if info.Viewers != nil {
				v = *info.Viewers
			} else if existing, ok := m.tracked[info.ID]; ok {
				v = existing.viewers
			}
			m.tracked[info.ID] = &trackedStream{info: info, viewers: v}
		}
		m.scheduleIdleDisconnectLocked()
		m.mu.Unlock()
	} else {
		m.mu.Lock()
		m.scheduleIdleDisconnectLocked()
		m.mu.Unlock()
	}
	m.broadcastState()
	return nil
}

// State builds a fresh ipc.StateUpdateMsg snapshot safe to send over IPC or WebSocket.
func (m *Manager) State() ipc.StateUpdateMsg {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.buildStateLocked()
}

// ServerSummary returns human-readable server metadata for UI display.
func (m *Manager) ServerSummary() (name, addr string, connected bool) {
	m.mu.RLock()
	defer m.mu.RUnlock()
	if !m.target.connected {
		return "", "", false
	}
	return m.target.serverName, formatHostPort(m.target.host, m.target.port), true
}

func (m *Manager) buildStateLocked() ipc.StateUpdateMsg {
	watchingIDs := make([]string, 0, len(m.watches))
	for id := range m.watches {
		watchingIDs = append(watchingIDs, id)
	}
	sort.Strings(watchingIDs)

	active := make([]ipc.StreamInfo, 0, len(m.tracked)+len(m.peerStreams))
	seen := make(map[string]struct{}, len(m.tracked))
	for _, tr := range m.tracked {
		enriched := m.enrichStreamLocked(tr.info, tr.viewers)
		active = append(active, enriched)
		seen[enriched.ID] = struct{}{}
	}
	for id, ps := range m.peerStreams {
		if _, exists := seen[id]; exists {
			continue
		}
		realNick := ps.RealNick
		realUID := ps.RealUID
		chID := ps.ChannelID
		if ts3Cl, ok := m.ts3ClientsByCLID[ps.RealCLID]; ok {
			if realNick == "" {
				realNick = ts3Cl.Nick
			}
			if realUID == "" {
				realUID = ts3Cl.UID
			}
			if chID == 0 {
				chID = ts3Cl.ChannelID
			}
		}
		clid := ps.CompanionCLID
		if clid == 0 {
			clid = ps.RealCLID
		}
		_, watching := m.watches[id]
		isSelf := (m.target.selfCLID != 0 && ps.RealCLID == m.target.selfCLID) ||
			(m.publishingStreamID != "" && id == m.publishingStreamID)
		active = append(active, ipc.StreamInfo{
			ID:        id,
			CLID:      clid,
			OwnerUID:  realUID,
			OwnerNick: realNick,
			RealCLID:  ps.RealCLID,
			RealUID:   realUID,
			RealNick:  realNick,
			ChannelID: chID,
			Name:      ps.Name,
			Source:    ps.Source,
			Audio:     ps.Audio,
			Viewers:   0,
			Watching:  watching,
			IsSelf:    isSelf,
			ViaPeer:   true,
		})
	}
	sort.Slice(active, func(i, j int) bool {
		if active[i].OwnerNick != active[j].OwnerNick {
			return active[i].OwnerNick < active[j].OwnerNick
		}
		return active[i].ID < active[j].ID
	})

	return ipc.StateUpdateMsg{
		Type:                     ipc.TypeStateUpdate,
		HandlerID:                m.target.handlerID,
		CompanionConnected:       m.companionConnected,
		CompanionCLID:            m.companionCLID,
		CompanionNick:            m.companionNick,
		ConnectionMode:           m.cfg.ConnectionMode,
		LocalStreamNotifications: m.cfg.LocalStreamNotifications,
		StreamP2P:                m.target.streamP2P,
		PublishingStreamID:       m.publishingStreamID,
		WatchingStreamIDs:        watchingIDs,
		ActiveStreams:            active,
		Error:                    m.lastErr,
		ErrorKind:                string(m.lastErrKind),
	}
}

func (m *Manager) enrichStreamLocked(info stream.Info, viewers int) ipc.StreamInfo {
	clid := uint16(info.ClientID)
	var ownerUID, ownerNick string
	var channelID uint64

	// Prefer live TS6 client view first.
	if m.client != nil {
		if cl, ok := m.client.View().Client(info.ClientID); ok {
			ownerNick = cl.Nickname
			channelID = uint64(cl.ChannelID)
			if cl.UID != nil {
				ownerUID = string(*cl.UID)
			}
		}
	}

	// Fill any missing fields from TS3 clients snapshot.
	if ts3Cl, ok := m.ts3ClientsByCLID[clid]; ok {
		if ownerNick == "" {
			ownerNick = ts3Cl.Nick
		}
		if ownerUID == "" {
			ownerUID = ts3Cl.UID
		}
		if channelID == 0 {
			channelID = ts3Cl.ChannelID
		}
	} else if ownerUID != "" {
		if ts3Cl, ok := m.ts3ClientsByUID[ownerUID]; ok {
			if ownerNick == "" {
				ownerNick = ts3Cl.Nick
			}
			if channelID == 0 {
				channelID = ts3Cl.ChannelID
			}
		}
	}

	src := "screen"
	if info.Source != nil {
		src = info.Source.String()
	}

	_, watching := m.watches[string(info.ID)]
	isSelf := (m.companionCLID != 0 && clid == m.companionCLID) ||
		(m.publishingStreamID != "" && string(info.ID) == m.publishingStreamID)

	// Associate stream with the real user (rather than Companion) whenever possible:
	// 1) Self stream -> our own TS3 client.
	// 2) Explicit TS3<->TS3 sendPluginCommand peer mapping (exact real_clid/real_uid).
	// 3) Companion nickname suffix match ("<RealNick> [Stream]" -> "<RealNick>") in TS3 roster.
	// 4) Otherwise (e.g. official TS6 Client user) the streaming CLID is already the real user.
	var realCLID uint16
	var realUID, realNick string

	if isSelf && m.target.selfCLID != 0 {
		realCLID = m.target.selfCLID
		realUID = m.target.selfUID
		realNick = m.target.selfNick
	} else if ps, ok := m.peerStreams[string(info.ID)]; ok && ps.RealCLID != 0 {
		realCLID = ps.RealCLID
		realUID = ps.RealUID
		realNick = ps.RealNick
		if ts3Cl, exists := m.ts3ClientsByCLID[realCLID]; exists {
			if realNick == "" {
				realNick = ts3Cl.Nick
			}
			if realUID == "" {
				realUID = ts3Cl.UID
			}
		}
	} else {
		for _, ps := range m.peerStreams {
			if ps.CompanionCLID != 0 && ps.CompanionCLID == clid && ps.RealCLID != 0 {
				realCLID = ps.RealCLID
				realUID = ps.RealUID
				realNick = ps.RealNick
				break
			}
		}
	}

	if realCLID == 0 && ownerNick != "" {
		suffix := m.cfg.NicknameSuffix
		if suffix == "" {
			suffix = " [Stream]"
		}
		if strings.HasSuffix(ownerNick, suffix) {
			baseNick := strings.TrimSpace(strings.TrimSuffix(ownerNick, suffix))
			if baseNick != "" {
				var fallback ipc.ClientInfo
				for _, ts3Cl := range m.ts3ClientsByCLID {
					if ts3Cl.CLID == clid || !strings.EqualFold(ts3Cl.Nick, baseNick) {
						continue
					}
					if channelID != 0 && ts3Cl.ChannelID == channelID {
						realCLID = ts3Cl.CLID
						realUID = ts3Cl.UID
						realNick = ts3Cl.Nick
						break
					}
					if fallback.CLID == 0 {
						fallback = ts3Cl
					}
				}
				if realCLID == 0 && fallback.CLID != 0 {
					realCLID = fallback.CLID
					realUID = fallback.UID
					realNick = fallback.Nick
				}
			}
		}
	}

	if realCLID == 0 {
		realCLID = clid
		realUID = ownerUID
		realNick = ownerNick
	}
	if realNick != "" {
		ownerNick = realNick
	}

	return ipc.StreamInfo{
		ID:        string(info.ID),
		CLID:      clid,
		OwnerUID:  ownerUID,
		OwnerNick: ownerNick,
		RealCLID:  realCLID,
		RealUID:   realUID,
		RealNick:  realNick,
		ChannelID: channelID,
		Name:      info.Name,
		Source:    src,
		Audio:     info.Audio,
		Viewers:   viewers,
		Watching:  watching,
		IsSelf:    isSelf,
	}
}

func (m *Manager) setClassifiedError(cerr *CompanionError, handlerID uint64) {
	if cerr == nil {
		return
	}
	m.mu.Lock()
	changed := m.lastErr != cerr.UserMessage || m.lastErrKind != cerr.Kind
	m.lastErr = cerr.UserMessage
	m.lastErrKind = cerr.Kind
	notifyFn := m.notifyListener
	m.mu.Unlock()

	m.broadcastState()

	if changed && notifyFn != nil && cerr.UserMessage != "" {
		level := "error"
		if cerr.Kind == ErrKindDuplicate || cerr.Kind == ErrKindChannelFull {
			level = "warn"
		}
		notifyFn(ipc.NotifyUserMsg{
			Type:      ipc.TypeNotifyUser,
			HandlerID: handlerID,
			Level:     level,
			Message:   cerr.UserMessage,
		})
	}
}

func (m *Manager) broadcastState() {
	m.mu.RLock()
	state := m.buildStateLocked()
	listeners := append([]func(ipc.StateUpdateMsg){}, m.stateListeners...)
	m.mu.RUnlock()

	for _, fn := range listeners {
		fn(state)
	}
}

// ClampNickname builds `<selfNick><suffix>` clamped safely to <= 30 UTF-8 runes
// (the TeamSpeak 3/6 non-SDK nickname limit).
func ClampNickname(selfNick, suffix string) string {
	base := strings.TrimSpace(selfNick)
	if base == "" {
		base = "TS3StreamBridge"
	}

	baseRunes := []rune(base)
	suffixRunes := []rune(suffix)

	if len(baseRunes)+len(suffixRunes) <= MaxNicknameRunes {
		return base + suffix
	}

	if len(suffixRunes) >= MaxNicknameRunes {
		return string(suffixRunes[:MaxNicknameRunes])
	}

	keepBase := MaxNicknameRunes - len(suffixRunes)
	if keepBase <= 0 {
		return string(suffixRunes[:MaxNicknameRunes])
	}
	trimmedBase := strings.TrimRight(string(baseRunes[:keepBase]), " ")
	if utf8.RuneCountInString(trimmedBase) == 0 {
		trimmedBase = string(baseRunes[:keepBase])
	}
	return trimmedBase + suffix
}

func hasStreamP2PExtension(ext string) bool {
	for _, tok := range strings.Split(ext, ",") {
		if strings.EqualFold(strings.TrimSpace(tok), teamspeak.ServerExtensionStreamP2P) {
			return true
		}
	}
	return false
}

func formatHostPort(host string, port uint16) string {
	if _, _, err := net.SplitHostPort(host); err == nil {
		return host
	}
	if port == 0 {
		port = 9987
	}
	return net.JoinHostPort(host, strconv.Itoa(int(port)))
}

var levelNumberRe = regexp.MustCompile(`(?i)(?:level|needed)[^0-9]{0,12}([0-9]{1,2})`)

// neededIdentityUpgradeLevel determines whether a Connect error indicates an
// insufficient identity security level and computes a safe target level (<= 26).
func neededIdentityUpgradeLevel(err error, currentLevel int) (int, bool) {
	if err == nil || currentLevel >= MaxAutoIdentityLevel {
		return 0, false
	}

	var serverErr *teamspeak.ServerError
	isIdentityErr := errors.Is(err, errcode.ClientCouldNotValidateIdentity)
	if errors.As(err, &serverErr) {
		msg := strings.ToLower(serverErr.Message + " " + serverErr.ExtraMessage)
		if strings.Contains(msg, "security level") || strings.Contains(msg, "identity level") || strings.Contains(msg, "insufficient") && strings.Contains(msg, "identity") {
			isIdentityErr = true
		}
		if isIdentityErr {
			if m := levelNumberRe.FindStringSubmatch(serverErr.ExtraMessage + " " + serverErr.Message); len(m) == 2 {
				if n, parseErr := strconv.Atoi(m[1]); parseErr == nil && n > currentLevel && n <= MaxAutoIdentityLevel {
					return n, true
				}
			}
		}
	}

	if !isIdentityErr {
		return 0, false
	}

	next := currentLevel + 4
	if next < 16 {
		next = 16
	}
	if next > MaxAutoIdentityLevel {
		next = MaxAutoIdentityLevel
	}
	if next <= currentLevel {
		return 0, false
	}
	return next, true
}

func mapPeerCause(cause stream.PeerCause) string {
	switch cause {
	case stream.PeerCauseStopped:
		return "stopped"
	case stream.PeerCauseLeft:
		return "left"
	case stream.PeerCauseDisconnected:
		return "disconnected"
	default:
		return "closed"
	}
}
