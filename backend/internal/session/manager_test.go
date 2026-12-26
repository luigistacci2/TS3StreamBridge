package session

import (
	"context"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"
	"unicode/utf8"

	teamspeak "github.com/honeybbq/teamspeak-go"
	"github.com/honeybbq/teamspeak-go/errcode"
	"github.com/honeybbq/teamspeak-go/stream"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
)

type fakeWatchHandle struct {
	mu           sync.Mutex
	offer        string
	events       []string
	onCand       func(stream.IceCandidate)
	onClosed     func(stream.PeerClosedEvent)
	left         bool
	answerCalled chan struct{}
	answerBlock  chan struct{}
}

func (f *fakeWatchHandle) Offer() string { return f.offer }

func (f *fakeWatchHandle) Answer(_ context.Context, sdp string, _ stream.SignalOptions) error {
	if f.answerCalled != nil {
		select {
		case f.answerCalled <- struct{}{}:
		default:
		}
	}
	if f.answerBlock != nil {
		<-f.answerBlock
	}
	f.mu.Lock()
	f.events = append(f.events, "answer:"+sdp)
	f.mu.Unlock()
	return nil
}

func (f *fakeWatchHandle) SendCandidate(_ context.Context, c stream.IceCandidate, _ stream.SignalOptions) error {
	f.mu.Lock()
	f.events = append(f.events, "cand:"+c.Candidate)
	f.mu.Unlock()
	return nil
}

func (f *fakeWatchHandle) Leave(_ context.Context) error {
	f.mu.Lock()
	f.left = true
	f.mu.Unlock()
	return nil
}

func (f *fakeWatchHandle) OnCandidate(fn func(stream.IceCandidate)) func() {
	f.mu.Lock()
	f.onCand = fn
	f.mu.Unlock()
	return func() {}
}

func (f *fakeWatchHandle) OnClosed(fn func(stream.PeerClosedEvent)) func() {
	f.mu.Lock()
	f.onClosed = fn
	f.mu.Unlock()
	return func() {}
}

func TestClampNickname(t *testing.T) {
	tests := []struct {
		nick   string
		suffix string
		want   string
	}{
		{"alice", " [Stream]", "alice [Stream]"},
		{"", " [Stream]", "TS3StreamBridge [Stream]"},
		{"VeryLongUserNicknameThatExceedsThirtyChars", " [Stream]", "VeryLongUserNicknameT [Stream]"},
		{"😀😁😂😃😄😅😆😇😈😉😊😋😌😍😎😏😐😑😒😓😔😕😖😗😘😙😚😛😜😝", " [Stream]", "😀😁😂😃😄😅😆😇😈😉😊😋😌😍😎😏😐😑😒😓😔 [Stream]"},
	}

	for _, tc := range tests {
		got := ClampNickname(tc.nick, tc.suffix)
		if runes := utf8.RuneCountInString(got); runes > MaxNicknameRunes {
			t.Errorf("ClampNickname(%q, %q) = %q (%d runes > %d)", tc.nick, tc.suffix, got, runes, MaxNicknameRunes)
		}
		if got != tc.want {
			t.Errorf("ClampNickname(%q, %q) = %q, want %q", tc.nick, tc.suffix, got, tc.want)
		}
	}
}

func TestResolveStreamForClientAndStateSnapshot(t *testing.T) {
	m := NewManager("", config.Default(), nil)
	m.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            7,
		Host:                 "198.51.100.10",
		Port:                 9987,
		ServerName:           "TS6 Test",
		CapabilityExtensions: "FILETIME,STREAM_P2P",
		StreamP2P:            false, // should still detect via CapabilityExtensions
		SelfCLID:             1,
		SelfNick:             "alice",
		ChannelID:            3,
		Clients: []ipc.ClientInfo{
			{CLID: 1, UID: "uid-self", Nick: "alice", ChannelID: 3},
			{CLID: 2, UID: "uid-bob", Nick: "BobStreamer", ChannelID: 3},
		},
	})

	src := stream.SourceWindow
	m.onStreamStarted(stream.Info{
		ID:       "stream-uuid-1",
		ClientID: 2,
		Name:     "Valorant",
		Source:   &src,
		Audio:    true,
	})

	st := m.State()
	if st.Type != ipc.TypeStateUpdate || st.HandlerID != 7 || !st.StreamP2P {
		t.Fatalf("unexpected state header: %+v", st)
	}
	if len(st.ActiveStreams) != 1 {
		t.Fatalf("ActiveStreams len = %d, want 1", len(st.ActiveStreams))
	}
	got := st.ActiveStreams[0]
	if got.OwnerNick != "BobStreamer" || got.OwnerUID != "uid-bob" || got.ChannelID != 3 || got.Source != "window" || !got.Audio {
		t.Fatalf("enriched stream mismatch: %+v", got)
	}

	// Resolve by CLID, UID, and case-insensitive nickname.
	if s, ok := m.ResolveStreamForClient(2, "", ""); !ok || s.ID != "stream-uuid-1" {
		t.Errorf("ResolveStreamForClient by clid failed: ok=%v s=%+v", ok, s)
	}
	if s, ok := m.ResolveStreamForClient(0, "uid-bob", ""); !ok || s.ID != "stream-uuid-1" {
		t.Errorf("ResolveStreamForClient by uid failed: ok=%v s=%+v", ok, s)
	}
	if s, ok := m.ResolveStreamForClient(0, "", "bobstreamer"); !ok || s.ID != "stream-uuid-1" {
		t.Errorf("ResolveStreamForClient by nick failed: ok=%v s=%+v", ok, s)
	}
	if _, ok := m.ResolveStreamForClient(99, "nope", "nobody"); ok {
		t.Errorf("ResolveStreamForClient should not match unknown client")
	}
}

func TestAnswerBeforeCandidateOrdering(t *testing.T) {
	m := NewManager("", config.Default(), nil)
	fh := &fakeWatchHandle{
		offer:        "v=0\r\nm=audio 9 ...\r\n",
		answerCalled: make(chan struct{}, 1),
		answerBlock:  make(chan struct{}),
	}

	offer, info, err := m.attachWatch("st-1", fh)
	if err != nil {
		t.Fatalf("attachWatch: %v", err)
	}
	if offer != fh.offer || info.ID != "st-1" {
		t.Fatalf("unexpected attachWatch result: offer=%q info=%+v", offer, info)
	}

	ctx := context.Background()

	// Send two candidates BEFORE answer is sent.
	if err := m.SendWatchCandidate(ctx, "st-1", stream.IceCandidate{Candidate: "cand-early-1"}); err != nil {
		t.Fatalf("SendWatchCandidate early 1: %v", err)
	}
	if err := m.SendWatchCandidate(ctx, "st-1", stream.IceCandidate{Candidate: "cand-early-2"}); err != nil {
		t.Fatalf("SendWatchCandidate early 2: %v", err)
	}

	// Start Answer concurrently and send a 3rd candidate while Answer is in flight.
	ansDone := make(chan error, 1)
	go func() {
		ansDone <- m.SendWatchAnswer(ctx, "st-1", "v=0-answer")
	}()
	<-fh.answerCalled
	if err := m.SendWatchCandidate(ctx, "st-1", stream.IceCandidate{Candidate: "cand-during-answer"}); err != nil {
		t.Fatalf("SendWatchCandidate during answer: %v", err)
	}
	close(fh.answerBlock)
	if err := <-ansDone; err != nil {
		t.Fatalf("SendWatchAnswer: %v", err)
	}

	// Send a 4th candidate after Answer completed.
	if err := m.SendWatchCandidate(ctx, "st-1", stream.IceCandidate{Candidate: "cand-after"}); err != nil {
		t.Fatalf("SendWatchCandidate after: %v", err)
	}

	fh.mu.Lock()
	got := append([]string(nil), fh.events...)
	fh.mu.Unlock()

	want := []string{
		"answer:v=0-answer",
		"cand:cand-early-1",
		"cand:cand-early-2",
		"cand:cand-during-answer",
		"cand:cand-after",
	}
	if len(got) != len(want) {
		t.Fatalf("events = %v, want %v", got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Errorf("event[%d] = %q, want %q (all=%v)", i, got[i], want[i], got)
		}
	}

	// LeaveWatch leaves handle and clears watching state.
	if err := m.LeaveWatch(ctx, "st-1"); err != nil {
		t.Fatalf("LeaveWatch: %v", err)
	}
	if !fh.left {
		t.Error("expected fakeWatchHandle.Leave to be called")
	}
	if len(m.State().WatchingStreamIDs) != 0 {
		t.Errorf("expected WatchingStreamIDs empty after leave, got %v", m.State().WatchingStreamIDs)
	}
}

func TestNeverConnectsWithoutStreamP2P(t *testing.T) {
	m := NewManager("", config.Default(), nil)
	m.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 "ts3.example.com",
		Port:                 9987,
		CapabilityExtensions: "",
		StreamP2P:            false,
	})

	if err := m.ConnectCompanion(context.Background()); err != ErrNotTS6Server {
		t.Fatalf("ConnectCompanion on non-TS6 server = %v, want ErrNotTS6Server", err)
	}
}

func TestNeededIdentityUpgradeLevel(t *testing.T) {
	errWithExplicit := fmt.Errorf("connect: %w", &teamspeak.ServerError{
		Code:         errcode.ClientCouldNotValidateIdentity,
		Message:      "could not validate client identity",
		ExtraMessage: "needed security level: 18",
	})
	lvl, ok := neededIdentityUpgradeLevel(errWithExplicit, 8)
	if !ok || lvl != 18 {
		t.Fatalf("neededIdentityUpgradeLevel(explicit 18) = (%d, %v), want (18, true)", lvl, ok)
	}

	errGeneric := fmt.Errorf("connect: %w", &teamspeak.ServerError{
		Code: errcode.ClientCouldNotValidateIdentity,
	})
	lvl, ok = neededIdentityUpgradeLevel(errGeneric, 8)
	if !ok || lvl != 16 {
		t.Fatalf("neededIdentityUpgradeLevel(generic from 8) = (%d, %v), want (16, true)", lvl, ok)
	}

	// Never upgrades past MaxAutoIdentityLevel.
	if lvl, ok := neededIdentityUpgradeLevel(errGeneric, MaxAutoIdentityLevel); ok {
		t.Fatalf("expected no upgrade above max level, got (%d, %v)", lvl, ok)
	}
}

func TestClassifyConnectErrorCategories(t *testing.T) {
	tests := []struct {
		name      string
		err       error
		wantKind  ErrorKind
		wantMsg   string
		retryable bool
	}{
		{
			name:      "server_full_errcode",
			err:       fmt.Errorf("connect: %w", &teamspeak.ServerError{Code: errcode.ServerMaxClientsReached, Message: "server maxclient reached"}),
			wantKind:  ErrKindServerFull,
			wantMsg:   ServerFullMessage,
			retryable: false,
		},
		{
			name:      "channel_full_errcode",
			err:       fmt.Errorf("move: %w", &teamspeak.ServerError{Code: errcode.ChannelMaxClientsReached, Message: "channel maxclient reached"}),
			wantKind:  ErrKindChannelFull,
			retryable: false,
		},
		{
			name:      "invalid_server_password",
			err:       fmt.Errorf("connect: %w", &teamspeak.ServerError{Code: errcode.ServerInvalidPassword, Message: "invalid server password"}),
			wantKind:  ErrKindAuth,
			retryable: false,
		},
		{
			name:      "insufficient_permissions",
			err:       fmt.Errorf("connect: %w", &teamspeak.ServerError{Code: errcode.PermissionsClientInsufficient, Message: "insufficient client permissions"}),
			wantKind:  ErrKindPermissions,
			retryable: false,
		},
		{
			name:      "banned",
			err:       fmt.Errorf("connect: %w", &teamspeak.ServerError{Code: errcode.ConnectFailedBanned, Message: "connection failed, you are banned"}),
			wantKind:  ErrKindPermissions,
			retryable: false,
		},
		{
			name:      "duplicate_clones",
			err:       fmt.Errorf("connect: %w", &teamspeak.ServerError{Code: errcode.ClientTooManyClonesConnected, Message: "too many clones already connected"}),
			wantKind:  ErrKindDuplicate,
			retryable: true,
		},
		{
			name:      "timeout",
			err:       fmt.Errorf("dial: %w", context.DeadlineExceeded),
			wantKind:  ErrKindTimeout,
			retryable: false,
		},
		{
			name:      "unsupported",
			err:       ErrNotTS6Server,
			wantKind:  ErrKindUnsupported,
			retryable: false,
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := ClassifyConnectError(tc.err)
			if got == nil {
				t.Fatalf("ClassifyConnectError returned nil")
			}
			if got.Kind != tc.wantKind {
				t.Errorf("Kind = %q, want %q", got.Kind, tc.wantKind)
			}
			if got.Retryable != tc.retryable {
				t.Errorf("Retryable = %v, want %v", got.Retryable, tc.retryable)
			}
			if tc.wantMsg != "" && got.UserMessage != tc.wantMsg {
				t.Errorf("UserMessage = %q, want exact %q", got.UserMessage, tc.wantMsg)
			}
			if got.UserMessage == "" {
				t.Errorf("UserMessage must not be empty")
			}
		})
	}
}

func TestOnDemandLifecycleZeroIdleReuseAndAutoDisconnect(t *testing.T) {
	cfg := config.Default()
	if cfg.ConnectionMode != config.ModeOnDemand {
		t.Fatalf("Default ConnectionMode = %q, want %q", cfg.ConnectionMode, config.ModeOnDemand)
	}

	m := NewManager("", cfg, nil)
	m.idleGraceNoUI = 80 * time.Millisecond
	m.idleGraceWithUI = 250 * time.Millisecond

	var connects atomic.Int32
	var disconnects atomic.Int32
	m.testConnectHook = func(context.Context) error {
		connects.Add(1)
		return nil
	}
	m.testDisconnectHook = func(context.Context) error {
		disconnects.Add(1)
		return nil
	}

	// 1. Connecting TS3 to a TS6 server in default on_demand mode must NOT connect Companion.
	m.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 "198.51.100.10",
		Port:                 9987,
		CapabilityExtensions: "STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "alice",
		ChannelID:            1,
	})
	time.Sleep(40 * time.Millisecond)
	if connects.Load() != 0 || m.State().CompanionConnected {
		t.Fatalf("expected 0 companion connects while idle, got connects=%d connected=%v", connects.Load(), m.State().CompanionConnected)
	}

	// 2. Channel change while idle must NOT connect Companion.
	m.OnChannelChanged(ipc.ChannelChangedMsg{HandlerID: 1, ChannelID: 2, ChannelName: "Room 2"})
	time.Sleep(30 * time.Millisecond)
	if connects.Load() != 0 {
		t.Fatalf("expected 0 connects after idle channel switch, got %d", connects.Load())
	}

	// 3. Opening UI panel triggers a single on-demand discovery connect.
	m.SetUIClientCount(1)
	deadline := time.Now().Add(1 * time.Second)
	for time.Now().Before(deadline) && !m.State().CompanionConnected {
		time.Sleep(10 * time.Millisecond)
	}
	if connects.Load() != 1 || !m.State().CompanionConnected {
		t.Fatalf("expected 1 companion connect on panel open, got connects=%d connected=%v", connects.Load(), m.State().CompanionConnected)
	}

	// 4. Starting publish AND watching simultaneously reuses the exact same Companion (no reconnect!).
	if err := m.EnsureConnected(context.Background()); err != nil {
		t.Fatalf("EnsureConnected reuse: %v", err)
	}
	m.SetPublishingStreamID("pub-1")
	fh := &fakeWatchHandle{offer: "v=0\r\n"}
	if _, _, err := m.attachWatch("watch-1", fh); err != nil {
		t.Fatalf("attachWatch: %v", err)
	}
	if connects.Load() != 1 {
		t.Fatalf("expected Companion reuse (connects=1), got %d", connects.Load())
	}

	// Companion must remain connected well past idleGraceNoUI & idleGraceWithUI while active.
	time.Sleep(320 * time.Millisecond)
	if !m.State().CompanionConnected || disconnects.Load() != 0 {
		t.Fatalf("companion disconnected prematurely while watch+publish active!")
	}

	// 5. Ending watch while still publishing keeps Companion connected.
	_ = m.LeaveWatch(context.Background(), "watch-1")
	time.Sleep(150 * time.Millisecond)
	if !m.State().CompanionConnected || disconnects.Load() != 0 {
		t.Fatalf("companion disconnected while still publishing!")
	}

	// 6. Ending publish and closing UI panel triggers debounced auto-disconnect (0 idle slots).
	m.SetPublishingStreamID("")
	m.SetUIClientCount(0)
	deadline = time.Now().Add(1 * time.Second)
	for time.Now().Before(deadline) && m.State().CompanionConnected {
		time.Sleep(15 * time.Millisecond)
	}
	if m.State().CompanionConnected || disconnects.Load() != 1 {
		t.Fatalf("expected auto-disconnect after all sessions ended; connected=%v disconnects=%d",
			m.State().CompanionConnected, disconnects.Load())
	}
}

func TestServerFullNoInfiniteRetriesAndExactMessage(t *testing.T) {
	m := NewManager("", config.Default(), nil)
	var attempts atomic.Int32
	m.testConnectHook = func(context.Context) error {
		attempts.Add(1)
		return &teamspeak.ServerError{
			Code:    errcode.ServerMaxClientsReached,
			Message: "server maxclient reached",
		}
	}

	var notified ipc.NotifyUserMsg
	var notifiedCount atomic.Int32
	m.OnNotify(func(n ipc.NotifyUserMsg) {
		notified = n
		notifiedCount.Add(1)
	})

	m.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            3,
		Host:                 "198.51.100.10",
		Port:                 9987,
		CapabilityExtensions: "STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "alice",
	})

	err := m.EnsureConnected(context.Background())
	if err == nil {
		t.Fatal("expected error when server is full")
	}
	if err.Error() != ServerFullMessage {
		t.Fatalf("err.Error() = %q, want exact %q", err.Error(), ServerFullMessage)
	}
	st := m.State()
	if st.Error != ServerFullMessage || st.ErrorKind != string(ErrKindServerFull) {
		t.Fatalf("unexpected state error: err=%q kind=%q", st.Error, st.ErrorKind)
	}
	if attempts.Load() != 1 {
		t.Fatalf("expected exactly 1 attempt (no infinite retries), got %d", attempts.Load())
	}
	if notifiedCount.Load() != 1 || notified.Message != ServerFullMessage {
		t.Fatalf("expected single notify with exact ServerFullMessage, got count=%d msg=%q", notifiedCount.Load(), notified.Message)
	}
}

func TestBeginActivityLeaveAllWatchesAndDuplicateServerConnected(t *testing.T) {
	m := NewManager("", config.Default(), nil)
	m.idleGraceNoUI = 60 * time.Millisecond
	m.idleGraceWithUI = 120 * time.Millisecond

	var connects atomic.Int32
	var disconnects atomic.Int32
	m.testConnectHook = func(context.Context) error {
		connects.Add(1)
		return nil
	}
	m.testDisconnectHook = func(context.Context) error {
		disconnects.Add(1)
		return nil
	}

	srvMsg := ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 "198.51.100.10",
		Port:                 9987,
		CapabilityExtensions: "STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "alice",
		ChannelID:            1,
	}
	m.OnServerConnected(srvMsg)

	// Duplicate server_connected on same tab must NOT bump targetGen or break on-demand state.
	genBefore := m.targetGen
	m.OnServerConnected(srvMsg)
	if m.targetGen != genBefore {
		t.Fatalf("duplicate server_connected bumped targetGen from %d to %d", genBefore, m.targetGen)
	}

	// Hold BeginActivity() across idleGraceNoUI: companion must NOT disconnect mid-operation.
	doneAct := m.BeginActivity()
	if err := m.EnsureConnected(context.Background()); err != nil {
		t.Fatalf("EnsureConnected: %v", err)
	}
	time.Sleep(150 * time.Millisecond)
	if !m.State().CompanionConnected || disconnects.Load() != 0 {
		t.Fatalf("companion disconnected while BeginActivity was held!")
	}

	// Attach a watch, release activity, then verify LeaveAllWatches clears it and arms auto-disconnect.
	fh := &fakeWatchHandle{offer: "v=0\r\n"}
	if _, _, err := m.attachWatch("w-close-test", fh); err != nil {
		t.Fatalf("attachWatch: %v", err)
	}
	doneAct()
	time.Sleep(120 * time.Millisecond)
	if !m.State().CompanionConnected {
		t.Fatalf("companion disconnected while watch active")
	}

	if err := m.LeaveAllWatches(context.Background()); err != nil {
		t.Fatalf("LeaveAllWatches: %v", err)
	}
	if !fh.left {
		t.Fatalf("expected LeaveAllWatches to leave watch handle")
	}
	deadline := time.Now().Add(1 * time.Second)
	for time.Now().Before(deadline) && m.State().CompanionConnected {
		time.Sleep(15 * time.Millisecond)
	}
	if m.State().CompanionConnected || disconnects.Load() != 1 {
		t.Fatalf("expected auto-disconnect after LeaveAllWatches; connected=%v disconnects=%d",
			m.State().CompanionConnected, disconnects.Load())
	}
}

func TestPeerStreamZeroSlotRealUserAssociationAndLocalNotifications(t *testing.T) {
	dir := t.TempDir()
	cfg := config.Default()
	m := NewManager(dir, cfg, nil)

	m.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 "198.51.100.10",
		Port:                 9987,
		CapabilityExtensions: "FILETIME,STREAM_P2P",
		StreamP2P:            true,
		SelfCLID:             1,
		SelfUID:              "uid-self",
		SelfNick:             "SelfUser",
		ChannelID:            5,
		Clients: []ipc.ClientInfo{
			{CLID: 1, UID: "uid-self", Nick: "SelfUser", ChannelID: 5},
			{CLID: 10, UID: "uid-alice", Nick: "Alice", ChannelID: 5},
			{CLID: 11, UID: "uid-bob", Nick: "Bob", ChannelID: 5},
			{CLID: 20, UID: "uid-ts6", Nick: "OfficialTS6", ChannelID: 5},
			{CLID: 62, UID: "uid-comp-alice", Nick: "Alice [Stream]", ChannelID: 5},
			{CLID: 63, UID: "uid-comp-bob", Nick: "Bob [Stream]", ChannelID: 5},
		},
	})

	// 1. Companion must remain disconnected (0 slots) in on_demand mode.
	if m.State().CompanionConnected {
		t.Fatalf("expected Companion disconnected at rest")
	}
	if !m.State().LocalStreamNotifications {
		t.Fatalf("expected LocalStreamNotifications enabled by default")
	}

	// 2. Zero-slot TS3<->TS3 peer announcement binds stream to real user Alice (CLID 10).
	m.OnPeerStream(ipc.PeerStreamMsg{
		Type:          ipc.TypePeerStream,
		HandlerID:     1,
		Active:        true,
		StreamID:      "peer-alice-1",
		RealCLID:      10,
		RealUID:       "uid-alice",
		RealNick:      "Alice",
		CompanionCLID: 62,
		ChannelID:     5,
		Source:        "screen",
		Audio:         true,
		Name:          "Display 1",
	})

	st := m.State()
	if st.CompanionConnected {
		t.Fatalf("peer discovery must keep Companion disconnected (0 slots)")
	}
	if len(st.ActiveStreams) != 1 {
		t.Fatalf("expected 1 active peer stream, got %d", len(st.ActiveStreams))
	}
	if st.ActiveStreams[0].RealCLID != 10 || st.ActiveStreams[0].RealNick != "Alice" || !st.ActiveStreams[0].ViaPeer {
		t.Fatalf("unexpected peer stream state: %+v", st.ActiveStreams[0])
	}

	// Right-click on real user Alice (CLID 10) resolves the stream immediately at 0 slots!
	resolved, ok := m.ResolveStreamForClient(10, "uid-alice", "Alice")
	if !ok || resolved.ID != "peer-alice-1" {
		t.Fatalf("ResolveStreamForClient(real Alice) failed: ok=%v got=%+v", ok, resolved)
	}

	// 3. When TS6 tracked streams also arrive (Companion active), deduplicate Alice's stream,
	// apply suffix fallback for Bob [Stream] -> Bob (CLID 11), and keep OfficialTS6 (CLID 20) intact.
	m.mu.Lock()
	m.tracked[stream.ID("peer-alice-1")] = &trackedStream{
		info: stream.Info{ID: "peer-alice-1", ClientID: 62, Name: "Display 1", Audio: true},
	}
	m.tracked[stream.ID("ts6-bob-2")] = &trackedStream{
		info: stream.Info{ID: "ts6-bob-2", ClientID: 63, Name: "Game Window", Audio: true},
	}
	m.tracked[stream.ID("ts6-official-3")] = &trackedStream{
		info: stream.Info{ID: "ts6-official-3", ClientID: 20, Name: "TS6 Screen", Audio: false},
	}
	m.mu.Unlock()

	st = m.State()
	if len(st.ActiveStreams) != 3 {
		t.Fatalf("expected 3 deduplicated streams, got %d: %+v", len(st.ActiveStreams), st.ActiveStreams)
	}
	if r, ok := m.ResolveStreamForClient(11, "uid-bob", "Bob"); !ok || r.ID != "ts6-bob-2" || r.RealCLID != 11 || r.OwnerNick != "Bob" {
		t.Fatalf("expected suffix fallback to associate Bob [Stream] with real Bob (CLID 11), got ok=%v %+v", ok, r)
	}
	if r, ok := m.ResolveStreamForClient(20, "uid-ts6", "OfficialTS6"); !ok || r.ID != "ts6-official-3" || r.RealCLID != 20 {
		t.Fatalf("expected official TS6 user resolution (CLID 20), got ok=%v %+v", ok, r)
	}

	// 4. Disabling local notifications persists and reflects immediately in State().
	if err := m.SetLocalStreamNotifications(false); err != nil {
		t.Fatalf("SetLocalStreamNotifications(false): %v", err)
	}
	if m.State().LocalStreamNotifications {
		t.Fatalf("expected LocalStreamNotifications=false in State()")
	}

	// 5. Stopping peer stream removes it cleanly.
	m.mu.Lock()
	delete(m.tracked, stream.ID("peer-alice-1"))
	m.mu.Unlock()
	m.OnPeerStream(ipc.PeerStreamMsg{
		Type:      ipc.TypePeerStream,
		HandlerID: 1,
		Active:    false,
		StreamID:  "peer-alice-1",
	})
	if _, ok := m.ResolveStreamForClient(10, "uid-alice", "Alice"); ok {
		t.Fatalf("expected stopped peer stream to be removed")
	}
}
