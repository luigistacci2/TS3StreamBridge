//go:build live

package publisher

import (
	"context"
	"log/slog"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	teamspeak "github.com/honeybbq/teamspeak-go"
	"github.com/honeybbq/teamspeak-go/client"
	"github.com/honeybbq/teamspeak-go/identity"
	"github.com/honeybbq/teamspeak-go/stream"
	"github.com/pion/rtcp"
	"github.com/pion/webrtc/v4"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/session"
)

func parseLiveHostPort(addr string) (string, uint16) {
	addr = strings.TrimSpace(addr)
	if h, p, err := net.SplitHostPort(addr); err == nil {
		if portNum, err := strconv.ParseUint(p, 10, 16); err == nil && portNum > 0 {
			return h, uint16(portNum)
		}
		return h, 9987
	}
	return addr, 9987
}

func TestLive_PublishAndReceiveNVENC(t *testing.T) {
	addr := strings.TrimSpace(os.Getenv("TS3SB_LIVE_ADDR"))
	if addr == "" {
		t.Skip("Set TS3SB_LIVE_ADDR=<host:port> to run live TeamSpeak 6 E2E test")
	}
	host, port := parseLiveHostPort(addr)
	captureExe := strings.TrimSpace(os.Getenv("TS3SB_CAPTURE_EXE"))
	if captureExe == "" {
		captureExe = filepath.Clean("../../../build/capture/ts3streambridge-capture.exe")
	}
	if _, err := os.Stat(captureExe); err != nil {
		t.Fatalf("capture exe missing at %s: %v", captureExe, err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 45*time.Second)
	defer cancel()

	// 1. Start publisher session manager + NVENC Publisher.
	pubDir := t.TempDir()
	cfg := config.Default()
	cfg.ConnectionMode = config.ModeOnDemand
	logger := slog.New(slog.NewTextHandler(os.Stderr, &slog.HandlerOptions{Level: slog.LevelInfo}))
	mgr := session.NewManager(pubDir, cfg, logger)
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = mgr.Close(dctx)
	}()

	mgr.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 host,
		Port:                 port,
		CapabilityExtensions: "FILETIME,STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "TS3SBE2EPub",
		ChannelID:            1,
	})

	pub := New("", captureExe, mgr, logger)
	defer func() {
		sctx, scancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer scancel()
		_ = pub.Stop(sctx)
	}()

	// 2. Connect an independent TS6 viewer client to verify real server-relayed discovery & WebRTC media.
	viewerID, err := identity.Generate(ctx, 8)
	if err != nil {
		t.Fatalf("viewer identity: %v", err)
	}
	viewerClient, err := client.New(viewerID, addr, "TS3SBE2EViewer")
	if err != nil {
		t.Fatalf("viewer client.New: %v", err)
	}
	if err := viewerClient.Connect(ctx); err != nil {
		t.Fatalf("viewer Connect: %v", err)
	}
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = viewerClient.DisconnectWithMessage(dctx, "E2E done")
	}()
	tVal, fVal := true, false
	_ = viewerClient.UpdateClient(ctx, teamspeak.ClientUpdateOptions{
		IsInputMuted:      &tVal,
		IsOutputMuted:     &tVal,
		HasInputHardware:  &fVal,
		HasOutputHardware: &fVal,
		IsAway:            &tVal,
	})
	if err := viewerClient.WaitView(ctx); err != nil {
		t.Fatalf("viewer WaitView: %v", err)
	}

	viewerStreams := stream.New(viewerClient, stream.Options{})
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = viewerStreams.Close(dctx)
	}()
	if !viewerStreams.Supported() {
		t.Fatalf("server %s does not advertise STREAM_P2P", addr)
	}

	startedCh := make(chan stream.Info, 4)
	viewerStreams.OnStarted(func(info stream.Info) {
		if info.Name == "VP9 Live E2E" {
			startedCh <- info
		}
	})

	// 3. Start publishing real desktop + libvpx VP9 (D3D11 GPU scaling, TS6 native codec) + WASAPI Opus!
	startTime := time.Now()
	if err := pub.Start(ctx, StartOptions{
		Name:        "VP9 Live E2E",
		Source:      "screen",
		SourceID:    "monitor:0",
		AudioMode:   "system",
		Width:       1280,
		Height:      720,
		FPS:         30,
		BitrateKbps: 4000,
		HWEncode:    true,
	}); err != nil {
		t.Fatalf("pub.Start: %v", err)
	}

	var discovered stream.Info
	select {
	case discovered = <-startedCh:
		t.Logf("Viewer discovered stream id=%s name=%q audio=%v in %v",
			discovered.ID, discovered.Name, discovered.Audio, time.Since(startTime))
	case <-time.After(15 * time.Second):
		t.Fatal("timed out waiting for viewer to discover published stream")
	}

	// 4. Viewer watches stream and establishes WebRTC PeerConnection.
	watchStart := time.Now()
	view, err := viewerStreams.Watch(ctx, discovered.ID, stream.WatchOptions{Message: "e2e"})
	if err != nil {
		t.Fatalf("viewer Watch: %v", err)
	}
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = view.Leave(dctx)
	}()

	t.Logf("Received publisher SDP offer (%d bytes) in %v", len(view.Offer()), time.Since(watchStart))

	pc, err := webrtc.NewPeerConnection(defaultWebRTCConfig(cfg.ICEServers()))
	if err != nil {
		t.Fatalf("viewer NewPeerConnection: %v", err)
	}
	defer pc.Close()

	var videoPkts, audioPkts atomic.Int64
	var videoBytes, audioBytes atomic.Int64
	var videoCodec, audioCodec atomic.Value
	iceUp := make(chan struct{})
	var iceOnce sync.Once

	pc.OnICEConnectionStateChange(func(st webrtc.ICEConnectionState) {
		t.Logf("Viewer ICE state: %s", st)
		if st == webrtc.ICEConnectionStateConnected || st == webrtc.ICEConnectionStateCompleted {
			iceOnce.Do(func() { close(iceUp) })
		}
	})

	pc.OnTrack(func(tr *webrtc.TrackRemote, _ *webrtc.RTPReceiver) {
		mime := tr.Codec().MimeType
		t.Logf("Viewer received track: kind=%s mime=%s pt=%d", tr.Kind(), mime, tr.PayloadType())
		if tr.Kind() == webrtc.RTPCodecTypeVideo {
			videoCodec.Store(mime)
			// Send an explicit PLI to test RTCP PLI -> NVENC IDR path!
			_ = pc.WriteRTCP([]rtcp.Packet{&rtcp.PictureLossIndication{MediaSSRC: uint32(tr.SSRC())}})
			for {
				pkt, _, err := tr.ReadRTP()
				if err != nil {
					return
				}
				videoPkts.Add(1)
				videoBytes.Add(int64(len(pkt.Payload)))
			}
		} else if tr.Kind() == webrtc.RTPCodecTypeAudio {
			audioCodec.Store(mime)
			for {
				pkt, _, err := tr.ReadRTP()
				if err != nil {
					return
				}
				audioPkts.Add(1)
				audioBytes.Add(int64(len(pkt.Payload)))
			}
		}
	})

	if err := pc.SetRemoteDescription(webrtc.SessionDescription{
		Type: webrtc.SDPTypeOffer,
		SDP:  view.Offer(),
	}); err != nil {
		t.Fatalf("viewer SetRemoteDescription: %v", err)
	}

	view.OnCandidate(func(c stream.IceCandidate) {
		_ = pc.AddICECandidate(webrtc.ICECandidateInit{
			Candidate:     c.Candidate,
			SDPMid:        c.SDPMid,
			SDPMLineIndex: c.SDPMLineIndex,
		})
	})

	localCands := make(chan webrtc.ICECandidateInit, 64)
	pc.OnICECandidate(func(c *webrtc.ICECandidate) {
		if c != nil {
			select {
			case localCands <- c.ToJSON():
			default:
			}
		}
	})

	answer, err := pc.CreateAnswer(nil)
	if err != nil {
		t.Fatalf("viewer CreateAnswer: %v", err)
	}
	if err := pc.SetLocalDescription(answer); err != nil {
		t.Fatalf("viewer SetLocalDescription: %v", err)
	}
	if err := view.Answer(ctx, answer.SDP, stream.SignalOptions{}); err != nil {
		t.Fatalf("view.Answer: %v", err)
	}
	go func() {
		for {
			select {
			case <-ctx.Done():
				return
			case c := <-localCands:
				_ = view.SendCandidate(ctx, stream.IceCandidate{
					Candidate:     c.Candidate,
					SDPMid:        c.SDPMid,
					SDPMLineIndex: c.SDPMLineIndex,
				}, stream.SignalOptions{})
			}
		}
	}()

	select {
	case <-iceUp:
		t.Logf("WebRTC ICE connected in %v!", time.Since(watchStart))
	case <-time.After(15 * time.Second):
		t.Fatal("timed out waiting for WebRTC ICE connection")
	}

	// Wait up to 6 seconds for both real H.264 video RTP and real Opus audio RTP packets.
	deadline := time.Now().Add(6 * time.Second)
	for time.Now().Before(deadline) {
		if videoPkts.Load() >= 30 && audioPkts.Load() >= 20 {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}

	st := pub.Status()
	t.Logf("LIVE E2E RESULT: encoder=%q hw=%v viewers=%d video_codec=%v video_pkts=%d video_bytes=%d audio_codec=%v audio_pkts=%d audio_bytes=%d",
		st.Encoder, st.HWEncoded, st.ViewerCount,
		videoCodec.Load(), videoPkts.Load(), videoBytes.Load(),
		audioCodec.Load(), audioPkts.Load(), audioBytes.Load())

	if gotCodec, _ := videoCodec.Load().(string); gotCodec != webrtc.MimeTypeVP9 {
		t.Errorf("expected video/VP9 codec for TS6 interop, got %q", gotCodec)
	}
	if videoPkts.Load() < 30 {
		t.Fatalf("expected >= 30 VP9 RTP packets, got %d", videoPkts.Load())
	}
	if audioPkts.Load() < 20 {
		t.Fatalf("expected >= 20 Opus RTP packets, got %d", audioPkts.Load())
	}
}
