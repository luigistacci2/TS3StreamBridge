package ipc

import (
	"bufio"
	"context"
	"encoding/json"
	"net"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestClientAuthHandshakeAndDispatch(t *testing.T) {
	serverConn, clientConn := net.Pipe()
	defer serverConn.Close()
	defer clientConn.Close()

	auth := AuthMsg{
		Token:   strings.Repeat("a", 64),
		UIURL:   "http://127.0.0.1:54321",
		UIToken: "test-ui-token",
	}

	// Read auth message on server side concurrently with NewClient (net.Pipe is unbuffered).
	authCh := make(chan AuthMsg, 1)
	errCh := make(chan error, 1)
	go func() {
		scanner := bufio.NewScanner(serverConn)
		if !scanner.Scan() {
			errCh <- scanner.Err()
			return
		}
		var got AuthMsg
		if err := json.Unmarshal(scanner.Bytes(), &got); err != nil {
			errCh <- err
			return
		}
		authCh <- got
	}()

	cli, err := NewClient(clientConn, auth, nil)
	if err != nil {
		t.Fatalf("NewClient: %v", err)
	}
	defer cli.Close()

	select {
	case err := <-errCh:
		t.Fatalf("server read auth: %v", err)
	case got := <-authCh:
		if got.Type != TypeAuth || got.Token != auth.Token || got.UIURL != auth.UIURL || got.UIToken != auth.UIToken {
			t.Fatalf("auth mismatch: got %+v, want %+v", got, auth)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for auth message")
	}

	var (
		gotConnected    ServerConnectedMsg
		gotDisconnected ServerDisconnectedMsg
		gotChannel      ChannelChangedMsg
		gotClients      ClientsSnapshotMsg
		gotAction       UIActionMsg
		gotShutdown     bool
		gotUnknown      string
	)

	handlers := Handlers{
		OnServerConnected:    func(m ServerConnectedMsg) { gotConnected = m },
		OnServerDisconnected: func(m ServerDisconnectedMsg) { gotDisconnected = m },
		OnChannelChanged:     func(m ChannelChangedMsg) { gotChannel = m },
		OnClientsSnapshot:    func(m ClientsSnapshotMsg) { gotClients = m },
		OnUIAction:           func(m UIActionMsg) { gotAction = m },
		OnShutdown:           func(ShutdownMsg) { gotShutdown = true },
		OnUnknown:            func(mt string, _ json.RawMessage) { gotUnknown = mt },
	}

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	loopDone := make(chan error, 1)
	go func() {
		loopDone <- cli.ReadLoop(ctx, func(msg Message) {
			if err := Dispatch(msg, handlers); err != nil {
				t.Errorf("Dispatch(%s): %v", msg.Type, err)
			}
		})
	}()

	frames := []any{
		ServerConnectedMsg{
			Type:                 TypeServerConnected,
			HandlerID:            1,
			Host:                 "198.51.100.10",
			Port:                 9987,
			ServerName:           "TS6 Beta",
			CapabilityExtensions: "FILETIME,STREAM_P2P",
			StreamP2P:            true,
			SelfCLID:             1,
			SelfUID:              "uid-1",
			SelfNick:             "alice",
			ChannelID:            10,
			ChannelName:          "Lobby",
			Clients:              []ClientInfo{{CLID: 1, UID: "uid-1", Nick: "alice", ChannelID: 10}},
		},
		ChannelChangedMsg{
			Type:        TypeChannelChanged,
			HandlerID:   1,
			ChannelID:   20,
			ChannelName: "Gaming",
		},
		ClientsSnapshotMsg{
			Type:      TypeClientsSnapshot,
			HandlerID: 1,
			Clients: []ClientInfo{
				{CLID: 1, UID: "uid-1", Nick: "alice", ChannelID: 20},
				{CLID: 2, UID: "uid-2", Nick: "friend", ChannelID: 20},
			},
		},
		UIActionMsg{
			Type:       TypeUIAction,
			Action:     ActionWatchClient,
			HandlerID:  1,
			TargetCLID: 2,
			TargetUID:  "uid-2",
			TargetNick: "friend",
		},
		ServerDisconnectedMsg{
			Type:      TypeServerDisconnected,
			HandlerID: 1,
		},
		map[string]any{"type": "future_msg", "x": 1},
		ShutdownMsg{Type: TypeShutdown},
	}

	for _, f := range frames {
		b, err := json.Marshal(f)
		if err != nil {
			t.Fatalf("marshal frame: %v", err)
		}
		if _, err := serverConn.Write(append(b, '\n')); err != nil {
			t.Fatalf("write frame: %v", err)
		}
	}
	_ = serverConn.Close()

	if err := <-loopDone; err != nil {
		t.Fatalf("ReadLoop returned error: %v", err)
	}

	if gotConnected.Host != "198.51.100.10" || !gotConnected.StreamP2P || len(gotConnected.Clients) != 1 {
		t.Errorf("gotConnected = %+v", gotConnected)
	}
	if gotChannel.ChannelID != 20 || gotChannel.ChannelName != "Gaming" {
		t.Errorf("gotChannel = %+v", gotChannel)
	}
	if len(gotClients.Clients) != 2 || gotClients.Clients[1].Nick != "friend" {
		t.Errorf("gotClients = %+v", gotClients)
	}
	if gotAction.Action != ActionWatchClient || gotAction.TargetCLID != 2 {
		t.Errorf("gotAction = %+v", gotAction)
	}
	if gotDisconnected.HandlerID != 1 {
		t.Errorf("gotDisconnected = %+v", gotDisconnected)
	}
	if gotUnknown != "future_msg" {
		t.Errorf("gotUnknown = %q, want future_msg", gotUnknown)
	}
	if !gotShutdown {
		t.Errorf("expected shutdown callback")
	}
}

func TestClientConcurrentSends(t *testing.T) {
	serverConn, clientConn := net.Pipe()
	defer serverConn.Close()
	defer clientConn.Close()

	const workers = 12
	const perWorker = 10
	expectedTotal := 1 + workers*perWorker // 1 auth + concurrent sends

	received := make([]string, 0, expectedTotal)
	readDone := make(chan error, 1)
	go func() {
		scanner := bufio.NewScanner(serverConn)
		scanner.Buffer(make([]byte, 64*1024), MaxLineBytes)
		for scanner.Scan() {
			var env Envelope
			if err := json.Unmarshal(scanner.Bytes(), &env); err != nil {
				readDone <- err
				return
			}
			received = append(received, env.Type)
			if len(received) == expectedTotal {
				readDone <- nil
				return
			}
		}
		readDone <- scanner.Err()
	}()

	cli, err := NewClient(clientConn, AuthMsg{Token: "tok", UIURL: "http://127.0.0.1:1234", UIToken: "u"}, nil)
	if err != nil {
		t.Fatalf("NewClient: %v", err)
	}
	defer cli.Close()

	var wg sync.WaitGroup
	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			for i := 0; i < perWorker; i++ {
				if err := cli.Send(NotifyUserMsg{
					Type:      TypeNotifyUser,
					HandlerID: uint64(id),
					Level:     "info",
					Message:   "hello",
				}); err != nil {
					t.Errorf("Send: %v", err)
				}
			}
		}(w)
	}
	wg.Wait()

	select {
	case err := <-readDone:
		if err != nil {
			t.Fatalf("server reader error: %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %d frames (got %d)", expectedTotal, len(received))
	}

	if len(received) != expectedTotal {
		t.Fatalf("received %d frames, want %d", len(received), expectedTotal)
	}
	if received[0] != TypeAuth {
		t.Fatalf("first message type = %q, want %q", received[0], TypeAuth)
	}
}
