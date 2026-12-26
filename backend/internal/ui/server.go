package ui

import (
	"context"
	"crypto/rand"
	"crypto/subtle"
	"embed"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"log/slog"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	"github.com/honeybbq/teamspeak-go/stream"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/session"
)

//go:embed web/*
var webFiles embed.FS

// PublishHandler is an optional Phase 4 extension point for capture/publish WS messages.
type PublishHandler interface {
	ListSources(ctx context.Context) (any, error)
	StartPublish(ctx context.Context, raw json.RawMessage) error
	StopPublish(ctx context.Context) error
	SetBitrate(kbps int)
	Status() any
}

type wsClient struct {
	conn      *websocket.Conn
	writeMu   sync.Mutex
	ctx       context.Context
	cancel    context.CancelFunc
	watchMu   sync.Mutex
	watchIDs  map[string]struct{}
}

func (c *wsClient) trackWatch(streamID string) {
	c.watchMu.Lock()
	if c.watchIDs == nil {
		c.watchIDs = make(map[string]struct{})
	}
	c.watchIDs[streamID] = struct{}{}
	c.watchMu.Unlock()
}

func (c *wsClient) untrackWatch(streamID string) {
	c.watchMu.Lock()
	delete(c.watchIDs, streamID)
	c.watchMu.Unlock()
}

func (c *wsClient) drainWatches() []string {
	c.watchMu.Lock()
	ids := make([]string, 0, len(c.watchIDs))
	for id := range c.watchIDs {
		ids = append(ids, id)
	}
	c.watchIDs = nil
	c.watchMu.Unlock()
	return ids
}

func (c *wsClient) sendJSON(v any) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	_ = c.conn.SetWriteDeadline(time.Now().Add(10 * time.Second))
	return c.conn.WriteJSON(v)
}

// Server serves the embedded WebView2/browser viewer UI and authenticated
// loopback WebSocket signaling bridge on 127.0.0.1:<ephemeral-port>.
type Server struct {
	mgr    *session.Manager
	logger *slog.Logger
	token  string

	mu         sync.RWMutex
	listener   net.Listener
	httpServer *http.Server
	baseURL    string
	port       string
	clients    map[*wsClient]struct{}
	pubHandler PublishHandler
}

// NewServer creates a new loopback UI Server backed by mgr.
func NewServer(mgr *session.Manager, logger *slog.Logger) (*Server, error) {
	if mgr == nil {
		return nil, errors.New("ui: session manager is nil")
	}
	if logger == nil {
		logger = slog.New(slog.DiscardHandler)
	}
	token, err := randomHexToken(32)
	if err != nil {
		return nil, fmt.Errorf("ui: generate token: %w", err)
	}

	return &Server{
		mgr:     mgr,
		logger:  logger,
		token:   token,
		clients: make(map[*wsClient]struct{}),
	}, nil
}

// SetPublishHandler attaches an optional Phase 4 publisher handler.
func (s *Server) SetPublishHandler(h PublishHandler) {
	s.mu.Lock()
	s.pubHandler = h
	s.mu.Unlock()
}

// Start binds strictly to 127.0.0.1:0 and begins serving HTTP and WebSocket traffic.
func (s *Server) Start() error {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return fmt.Errorf("ui: listen 127.0.0.1:0: %w", err)
	}

	_, port, err := net.SplitHostPort(ln.Addr().String())
	if err != nil {
		_ = ln.Close()
		return fmt.Errorf("ui: parse listener addr: %w", err)
	}

	subFS, err := fs.Sub(webFiles, "web")
	if err != nil {
		_ = ln.Close()
		return fmt.Errorf("ui: embed web fs: %w", err)
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		s.handleHTTP(subFS, w, r)
	})
	mux.HandleFunc("/ws", s.handleWS)

	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
	}

	s.mu.Lock()
	s.listener = ln
	s.httpServer = srv
	s.port = port
	s.baseURL = "http://127.0.0.1:" + port
	s.mu.Unlock()

	go func() {
		if err := srv.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			s.logger.Error("ui http server error", "err", err)
		}
	}()

	s.logger.Info("ui server listening", "url", s.baseURL)
	return nil
}

// URL returns the base loopback URL (e.g. "http://127.0.0.1:54321").
func (s *Server) URL() string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.baseURL
}

// Token returns the random 256-bit hex UI authentication token.
func (s *Server) Token() string {
	return s.token
}

// PageURL builds an authenticated viewer URL with optional mode and stream_id query parameters.
func (s *Server) PageURL(mode, streamID string) string {
	q := url.Values{}
	q.Set("token", s.token)
	if mode != "" {
		q.Set("mode", mode)
	}
	if streamID != "" {
		q.Set("stream_id", streamID)
	}
	return s.URL() + "/?" + q.Encode()
}

// HasClients reports whether at least one viewer WebSocket client is currently connected.
func (s *Server) HasClients() bool {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.clients) > 0
}

// Close shuts down the HTTP server and closes all active WebSocket connections.
func (s *Server) Close(ctx context.Context) error {
	s.mu.Lock()
	srv := s.httpServer
	clients := make([]*wsClient, 0, len(s.clients))
	for c := range s.clients {
		clients = append(clients, c)
	}
	s.clients = make(map[*wsClient]struct{})
	s.mu.Unlock()

	for _, c := range clients {
		_ = c.conn.Close()
	}
	if srv != nil {
		return srv.Shutdown(ctx)
	}
	return nil
}

// BroadcastState pushes the current session state, settings, and ICE servers to all UI clients.
func (s *Server) BroadcastState(state ipc.StateUpdateMsg) {
	s.broadcast(s.buildStatePayload(state))
}

// BroadcastCommand pushes a TS3-triggered UI command (open_panel, watch, start_stream, settings)
// to connected UI clients.
func (s *Server) BroadcastCommand(action, streamID string) {
	s.broadcast(map[string]any{
		"type":      "command",
		"action":    action,
		"stream_id": streamID,
	})
}

// BroadcastToast pushes a transient toast notification to connected UI clients.
func (s *Server) BroadcastToast(level, message string) {
	s.broadcast(map[string]any{
		"type":    "toast",
		"level":   level,
		"message": message,
	})
}

// SendWatchCandidate forwards a remote publisher ICE candidate to connected UI clients.
func (s *Server) SendWatchCandidate(streamID string, cand stream.IceCandidate) {
	msg := map[string]any{
		"type":      "watch_candidate",
		"stream_id": streamID,
		"candidate": cand.Candidate,
	}
	if cand.SDPMid != nil {
		msg["sdp_mid"] = *cand.SDPMid
	}
	if cand.SDPMLineIndex != nil {
		msg["sdp_mline_index"] = *cand.SDPMLineIndex
	}
	s.broadcast(msg)
}

// SendWatchClosed notifies connected UI clients that a watched stream peer closed.
func (s *Server) SendWatchClosed(streamID, cause string, reason uint32) {
	s.broadcast(map[string]any{
		"type":      "watch_closed",
		"stream_id": streamID,
		"cause":     cause,
		"reason":    reason,
	})
}

func (s *Server) buildStatePayload(state ipc.StateUpdateMsg) map[string]any {
	cfg := s.mgr.Config()
	serverName, serverAddr, serverConnected := s.mgr.ServerSummary()
	s.mu.RLock()
	h := s.pubHandler
	s.mu.RUnlock()

	payload := map[string]any{
		"type":             "state",
		"state":            state,
		"settings":         cfg,
		"ice_servers":      cfg.ICEServers(),
		"server_name":      serverName,
		"server_addr":      serverAddr,
		"server_connected": serverConnected,
	}
	if h != nil {
		payload["publish_status"] = h.Status()
	}
	return payload
}

func (s *Server) broadcast(payload any) {
	s.mu.RLock()
	clients := make([]*wsClient, 0, len(s.clients))
	for c := range s.clients {
		clients = append(clients, c)
	}
	s.mu.RUnlock()

	for _, c := range clients {
		if err := c.sendJSON(payload); err != nil {
			s.logger.Debug("ui ws write failed", "err", err)
		}
	}
}

func (s *Server) validToken(tok string) bool {
	if len(tok) != len(s.token) {
		return false
	}
	return subtle.ConstantTimeCompare([]byte(tok), []byte(s.token)) == 1
}

func (s *Server) validOrigin(r *http.Request) bool {
	origin := strings.TrimSpace(r.Header.Get("Origin"))
	if origin == "" {
		return true
	}
	s.mu.RLock()
	port := s.port
	s.mu.RUnlock()

	allowed1 := "http://127.0.0.1:" + port
	allowed2 := "http://localhost:" + port
	return strings.EqualFold(origin, allowed1) || strings.EqualFold(origin, allowed2)
}

func (s *Server) handleHTTP(subFS fs.FS, w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	// Enforce token authentication on "/" (and "/index.html").
	if r.URL.Path == "/" || r.URL.Path == "/index.html" {
		if !s.validToken(r.URL.Query().Get("token")) {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		data, err := fs.ReadFile(subFS, "index.html")
		if err != nil {
			http.Error(w, "internal error", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(data)
		return
	}

	// Serve embedded static assets (styles.css, app.js).
	clean := strings.TrimPrefix(r.URL.Path, "/")
	if clean != "styles.css" && clean != "app.js" {
		http.NotFound(w, r)
		return
	}
	data, err := fs.ReadFile(subFS, clean)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	if strings.HasSuffix(clean, ".css") {
		w.Header().Set("Content-Type", "text/css; charset=utf-8")
	} else {
		w.Header().Set("Content-Type", "application/javascript; charset=utf-8")
	}
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

func (s *Server) handleWS(w http.ResponseWriter, r *http.Request) {
	if !s.validToken(r.URL.Query().Get("token")) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	if !s.validOrigin(r) {
		http.Error(w, "forbidden origin", http.StatusForbidden)
		return
	}

	upgrader := websocket.Upgrader{
		ReadBufferSize:  64 * 1024,
		WriteBufferSize: 64 * 1024,
		CheckOrigin:     s.validOrigin,
	}
	conn, err := upgrader.Upgrade(w, r, nil)
	if err != nil {
		s.logger.Debug("ui ws upgrade failed", "err", err)
		return
	}
	conn.SetReadLimit(ipc.MaxLineBytes)

	connCtx, connCancel := context.WithCancel(context.Background())
	client := &wsClient{conn: conn, ctx: connCtx, cancel: connCancel}
	s.mu.Lock()
	s.clients[client] = struct{}{}
	s.mu.Unlock()
	autoDiscover := r.URL.Query().Get("discover") != "0"
	s.mgr.AddUIClient(autoDiscover)

	defer func() {
		connCancel()
		watchedIDs := client.drainWatches()
		s.mu.Lock()
		delete(s.clients, client)
		s.mu.Unlock()

		// Leave any streams watched by this closed viewer window so server peer state
		// and on-demand idle auto-disconnect are never leaked when closed via OS X / Alt+F4.
		rem := s.mgr.RemoveUIClient()
		if len(watchedIDs) > 0 || rem == 0 {
			lctx, lcancel := context.WithTimeout(context.Background(), 4*time.Second)
			if rem == 0 {
				_ = s.mgr.LeaveAllWatches(lctx)
			} else {
				for _, id := range watchedIDs {
					_ = s.mgr.LeaveWatch(lctx, id)
				}
			}
			lcancel()
		}
		_ = conn.Close()
	}()

	// Push initial state immediately upon connect.
	_ = client.sendJSON(s.buildStatePayload(s.mgr.State()))

	for {
		_, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		s.handleWSMessage(client, data)
	}
}

func (s *Server) handleWSMessage(c *wsClient, raw []byte) {
	var env struct {
		Type string `json:"type"`
	}
	if err := json.Unmarshal(raw, &env); err != nil {
		_ = c.sendJSON(map[string]any{"type": "toast", "level": "error", "message": "Invalid JSON command"})
		return
	}

	switch env.Type {
	case "get_state":
		_ = c.sendJSON(s.buildStatePayload(s.mgr.State()))

	case "refresh_streams":
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			if err := s.mgr.RefreshStreams(ctx); err != nil {
				_ = c.sendJSON(map[string]any{
					"type":    "toast",
					"level":   "error",
					"message": err.Error(),
				})
			}
		}()

	case "connect_companion":
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			if err := s.mgr.ConnectCompanion(ctx); err != nil {
				_ = c.sendJSON(map[string]any{
					"type":    "toast",
					"level":   "error",
					"message": err.Error(),
				})
			} else {
				_ = c.sendJSON(map[string]any{
					"type":    "toast",
					"level":   "info",
					"message": "TS6 Companion connected",
				})
			}
		}()

	case "disconnect_companion":
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			if err := s.mgr.DisconnectCompanion(ctx); err != nil {
				_ = c.sendJSON(map[string]any{
					"type":    "toast",
					"level":   "warn",
					"message": fmt.Sprintf("Disconnect warning: %v", err),
				})
			} else {
				_ = c.sendJSON(map[string]any{
					"type":    "toast",
					"level":   "info",
					"message": "TS6 Companion disconnected",
				})
			}
		}()

	case "watch":
		var req struct {
			StreamID string `json:"stream_id"`
			Message  string `json:"message"`
		}
		if err := json.Unmarshal(raw, &req); err != nil || req.StreamID == "" {
			_ = c.sendJSON(map[string]any{
				"type":      "watch_error",
				"stream_id": req.StreamID,
				"error":     "missing stream_id",
			})
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(c.ctx, 45*time.Second)
			defer cancel()
			offerSDP, streamInfo, err := s.mgr.StartWatch(ctx, req.StreamID, req.Message)
			if err != nil {
				if c.ctx.Err() != nil {
					return
				}
				_ = c.sendJSON(map[string]any{
					"type":      "watch_error",
					"stream_id": req.StreamID,
					"error":     err.Error(),
				})
				return
			}
			if c.ctx.Err() != nil {
				lctx, lcancel := context.WithTimeout(context.Background(), 3*time.Second)
				_ = s.mgr.LeaveWatch(lctx, req.StreamID)
				lcancel()
				return
			}
			c.trackWatch(req.StreamID)
			_ = c.sendJSON(map[string]any{
				"type":      "watch_offer",
				"stream_id": req.StreamID,
				"stream":    streamInfo,
				"sdp":       offerSDP,
			})
		}()

	case "watch_answer":
		var req struct {
			StreamID string `json:"stream_id"`
			SDP      string `json:"sdp"`
		}
		if err := json.Unmarshal(raw, &req); err != nil || req.StreamID == "" || req.SDP == "" {
			_ = c.sendJSON(map[string]any{
				"type":      "watch_error",
				"stream_id": req.StreamID,
				"error":     "invalid watch_answer payload",
			})
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(c.ctx, 10*time.Second)
			defer cancel()
			if err := s.mgr.SendWatchAnswer(ctx, req.StreamID, req.SDP); err != nil && c.ctx.Err() == nil {
				_ = c.sendJSON(map[string]any{
					"type":      "watch_error",
					"stream_id": req.StreamID,
					"error":     fmt.Sprintf("send answer failed: %v", err),
				})
			}
		}()

	case "watch_candidate":
		var req struct {
			StreamID      string  `json:"stream_id"`
			Candidate     string  `json:"candidate"`
			SDPMid        *string `json:"sdp_mid"`
			SDPMLineIndex *uint16 `json:"sdp_mline_index"`
		}
		if err := json.Unmarshal(raw, &req); err != nil || req.StreamID == "" {
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(c.ctx, 10*time.Second)
			defer cancel()
			err := s.mgr.SendWatchCandidate(ctx, req.StreamID, stream.IceCandidate{
				Candidate:     req.Candidate,
				SDPMid:        req.SDPMid,
				SDPMLineIndex: req.SDPMLineIndex,
			})
			if err != nil && c.ctx.Err() == nil {
				s.logger.Debug("send watch candidate failed", "stream_id", req.StreamID, "err", err)
			}
		}()

	case "watch_leave":
		var req struct {
			StreamID string `json:"stream_id"`
		}
		if err := json.Unmarshal(raw, &req); err != nil || req.StreamID == "" {
			return
		}
		c.untrackWatch(req.StreamID)
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			_ = s.mgr.LeaveWatch(ctx, req.StreamID)
		}()

	case "update_settings":
		var req struct {
			Settings config.Config `json:"settings"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			_ = c.sendJSON(map[string]any{
				"type":    "toast",
				"level":   "error",
				"message": fmt.Sprintf("Invalid settings: %v", err),
			})
			return
		}
		if err := s.mgr.UpdateConfig(req.Settings); err != nil {
			_ = c.sendJSON(map[string]any{
				"type":    "toast",
				"level":   "error",
				"message": fmt.Sprintf("Failed to save settings: %v", err),
			})
			return
		}
		_ = c.sendJSON(map[string]any{
			"type":    "toast",
			"level":   "info",
			"message": "Settings saved",
		})

	case "list_sources":
		s.mu.RLock()
		h := s.pubHandler
		s.mu.RUnlock()
		if h == nil {
			_ = c.sendJSON(map[string]any{
				"type":    "sources",
				"sources": []any{},
				"ready":   false,
			})
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			sources, err := h.ListSources(ctx)
			if err != nil {
				_ = c.sendJSON(map[string]any{"type": "toast", "level": "error", "message": err.Error()})
				return
			}
			_ = c.sendJSON(map[string]any{"type": "sources", "sources": sources, "ready": true})
		}()

	case "start_publish":
		s.mu.RLock()
		h := s.pubHandler
		s.mu.RUnlock()
		if h == nil {
			_ = c.sendJSON(map[string]any{
				"type":    "toast",
				"level":   "warn",
				"message": "Stream publishing is not enabled yet (Phase 4 capture module).",
			})
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			if err := h.StartPublish(ctx, raw); err != nil {
				var cerr *session.CompanionError
				msg := err.Error()
				if errors.As(err, &cerr) {
					msg = cerr.UserMessage
				}
				_ = c.sendJSON(map[string]any{"type": "toast", "level": "error", "message": msg})
			}
		}()

	case "stop_publish":
		s.mu.RLock()
		h := s.pubHandler
		s.mu.RUnlock()
		if h == nil {
			_ = c.sendJSON(map[string]any{
				"type":    "toast",
				"level":   "info",
				"message": "No active published stream",
			})
			return
		}
		go func() {
			ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			if err := h.StopPublish(ctx); err != nil {
				_ = c.sendJSON(map[string]any{"type": "toast", "level": "error", "message": err.Error()})
			} else {
				_ = c.sendJSON(map[string]any{"type": "toast", "level": "info", "message": "Stream stopped"})
			}
		}()

	case "set_bitrate":
		var req struct {
			BitrateKbps int `json:"bitrate_kbps"`
		}
		if err := json.Unmarshal(raw, &req); err != nil || req.BitrateKbps <= 0 {
			return
		}
		s.mu.RLock()
		h := s.pubHandler
		s.mu.RUnlock()
		if h != nil {
			h.SetBitrate(req.BitrateKbps)
		}
	}
}

// BroadcastPublishStatus pushes live publisher status (encoder, viewer count, bitrate) to all UI clients.
func (s *Server) BroadcastPublishStatus(status any) {
	s.broadcast(map[string]any{
		"type":   "publish_status",
		"status": status,
	})
}

func randomHexToken(byteLen int) (string, error) {
	b := make([]byte, byteLen)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return hex.EncodeToString(b), nil
}
