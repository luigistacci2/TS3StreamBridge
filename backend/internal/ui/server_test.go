package ui

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/session"
)

func TestServerTokenAuthOriginAndBroadcast(t *testing.T) {
	mgr := session.NewManager(t.TempDir(), config.Default(), nil)
	srv, err := NewServer(mgr, nil)
	if err != nil {
		t.Fatalf("NewServer: %v", err)
	}
	if err := srv.Start(); err != nil {
		t.Fatalf("Start: %v", err)
	}
	defer func() {
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		_ = srv.Close(ctx)
	}()

	// 1. Missing/wrong token on "/" must be rejected with 401.
	resp, err := http.Get(srv.URL() + "/")
	if err != nil {
		t.Fatalf("GET / without token: %v", err)
	}
	_ = resp.Body.Close()
	if resp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("GET / without token status = %d, want 401", resp.StatusCode)
	}

	resp, err = http.Get(srv.URL() + "/?token=wrong")
	if err != nil {
		t.Fatalf("GET / wrong token: %v", err)
	}
	_ = resp.Body.Close()
	if resp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("GET / wrong token status = %d, want 401", resp.StatusCode)
	}

	// 2. Valid token on "/" succeeds with HTML.
	resp, err = http.Get(srv.PageURL("panel", ""))
	if err != nil {
		t.Fatalf("GET / valid token: %v", err)
	}
	_ = resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("GET / valid token status = %d, want 200", resp.StatusCode)
	}
	if !strings.Contains(resp.Header.Get("Content-Type"), "text/html") {
		t.Errorf("Content-Type = %q, want text/html", resp.Header.Get("Content-Type"))
	}

	// 3. WebSocket upgrade rejects wrong token and foreign Origin.
	wsBase := strings.Replace(srv.URL(), "http://", "ws://", 1)
	_, wsResp, err := websocket.DefaultDialer.Dial(wsBase+"/ws?token=bad", nil)
	if err == nil {
		t.Fatal("expected WS dial with bad token to fail")
	}
	if wsResp == nil || wsResp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("WS bad token status = %v, want 401", wsResp)
	}

	foreignHdr := http.Header{"Origin": []string{"https://evil.example.com"}}
	_, wsResp, err = websocket.DefaultDialer.Dial(wsBase+"/ws?token="+srv.Token(), foreignHdr)
	if err == nil {
		t.Fatal("expected WS dial with foreign Origin to fail")
	}
	if wsResp == nil || wsResp.StatusCode != http.StatusForbidden {
		t.Fatalf("WS foreign Origin status = %v, want 403", wsResp)
	}

	// 4. Valid loopback Origin and token succeeds and receives initial state + broadcasts.
	goodHdr := http.Header{"Origin": []string{srv.URL()}}
	conn, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws?token="+srv.Token(), goodHdr)
	if err != nil {
		t.Fatalf("WS valid dial failed: %v", err)
	}
	defer conn.Close()

	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	_, initialRaw, err := conn.ReadMessage()
	if err != nil {
		t.Fatalf("read initial WS message: %v", err)
	}
	if !srv.HasClients() {
		t.Fatal("expected HasClients() == true after initial WS state")
	}
	var initial struct {
		Type       string                 `json:"type"`
		State      ipc.StateUpdateMsg     `json:"state"`
		Settings   config.Config          `json:"settings"`
		ICEServers []config.ICEServerJSON `json:"ice_servers"`
	}
	if err := json.Unmarshal(initialRaw, &initial); err != nil {
		t.Fatalf("unmarshal initial state: %v", err)
	}
	if initial.Type != "state" || len(initial.ICEServers) == 0 || initial.Settings.ConnectionMode != config.ModeOnDemand {
		t.Fatalf("unexpected initial state payload: %+v", initial)
	}

	// Trigger a state broadcast and confirm client receives it.
	srv.BroadcastState(ipc.StateUpdateMsg{
		Type:               ipc.TypeStateUpdate,
		HandlerID:          42,
		CompanionConnected: true,
		StreamP2P:          true,
		ConnectionMode:     config.ModeAlwaysSync,
	})

	_, nextRaw, err := conn.ReadMessage()
	if err != nil {
		t.Fatalf("read broadcast state: %v", err)
	}
	var next struct {
		Type  string             `json:"type"`
		State ipc.StateUpdateMsg `json:"state"`
	}
	if err := json.Unmarshal(nextRaw, &next); err != nil {
		t.Fatalf("unmarshal broadcast state: %v", err)
	}
	if next.Type != "state" || next.State.HandlerID != 42 || !next.State.CompanionConnected {
		t.Fatalf("unexpected broadcast payload: %+v", next)
	}
}
