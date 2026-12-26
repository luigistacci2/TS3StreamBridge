//go:build windows && live

package ui

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/honeybbq/teamspeak-go/stream"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/publisher"
	"ts3streambridge-backend/internal/session"
)

type chromiumDecodeStats struct {
	ICEState             string `json:"ice_state"`
	ConnState            string `json:"conn_state"`
	VideoPacketsReceived uint64 `json:"video_packets_received"`
	VideoBytesReceived   uint64 `json:"video_bytes_received"`
	FramesReceived       uint64 `json:"frames_received"`
	FramesDecoded        uint64 `json:"frames_decoded"`
	FramesDropped        uint64 `json:"frames_dropped"`
	KeyFramesDecoded     uint64 `json:"key_frames_decoded"`
	FrameWidth           uint32 `json:"frame_width"`
	FrameHeight          uint32 `json:"frame_height"`
	VideoElementWidth    uint32 `json:"video_el_width"`
	VideoElementHeight   uint32 `json:"video_el_height"`
	VideoCodecMime       string `json:"video_codec_mime"`
	DecoderImpl          string `json:"decoder_impl"`
	AudioPacketsReceived uint64 `json:"audio_packets_received"`
	AudioBytesReceived   uint64 `json:"audio_bytes_received"`
	LastError            string `json:"last_error"`
}

// TestLive_NVENC_PublisherToRealWebView2Chromium verifies the complete real-world pipeline
// over a live TeamSpeak 6 server (configured via TS3SB_LIVE_ADDR), INCLUDING REAL VP9 VIDEO DECODING
// inside Edge WebView2 Chromium's libwebrtc engine (`framesDecoded >= 10`, `frameWidth == 1280`,
// `frameHeight == 720`, `audioPacketsReceived >= 10`):
//
//	ts3streambridge-capture.exe (WGC Borderless + D3D11 GPU Scaling + libvpx VP9 + WASAPI Opus)
//	  -> publisher.Publisher (Pion v4, m=video PT 98 VP9/99 RTX first, m=audio PT 111 Opus second)
//	  -> Live TS6 Server STREAM_P2P signaling
//	  -> session.Manager (default on_demand mode)
//	  -> ts3streambridge-viewer.exe (real Edge WebView2 Chromium libwebrtc inside Win32 Job Object)
func TestLive_NVENC_PublisherToRealWebView2Chromium(t *testing.T) {
	liveAddr := strings.TrimSpace(os.Getenv("TS3SB_LIVE_ADDR"))
	if liveAddr == "" {
		t.Skip("Set TS3SB_LIVE_ADDR=<host:port> to run live Chromium WebView2 E2E test")
	}
	liveHost := liveAddr
	var livePort uint16 = 9987
	if h, p, err := net.SplitHostPort(liveAddr); err == nil {
		liveHost = h
		if pn, err := strconv.ParseUint(p, 10, 16); err == nil && pn > 0 {
			livePort = uint16(pn)
		}
	}

	viewerExe := resolveTestViewerExe(t)
	captureExe := strings.TrimSpace(os.Getenv("TS3SB_CAPTURE_EXE"))
	if captureExe == "" {
		var err error
		captureExe, err = filepath.Abs(filepath.Join("..", "..", "..", "build", "capture", "ts3streambridge-capture.exe"))
		if err != nil {
			t.Fatalf("abs capture exe: %v", err)
		}
	}
	if _, err := os.Stat(captureExe); err != nil {
		t.Fatalf("ts3streambridge-capture.exe missing at %s: %v", captureExe, err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 50*time.Second)
	defer cancel()

	logger := slog.New(slog.NewTextHandler(os.Stderr, &slog.HandlerOptions{Level: slog.LevelInfo}))

	// 1. Publisher side (on-demand manager + VP9 publisher)
	pubCfg := config.Default()
	pubMgr := session.NewManager(t.TempDir(), pubCfg, logger.With("side", "pub"))
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = pubMgr.Close(dctx)
	}()
	pubMgr.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 liveHost,
		Port:                 livePort,
		CapabilityExtensions: "FILETIME,STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "TS3SBChrPub",
		ChannelID:            1,
	})
	pub := publisher.New("", captureExe, pubMgr, logger.With("side", "pub"))
	defer func() {
		sctx, scancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer scancel()
		_ = pub.Stop(sctx)
	}()

	// 2. Viewer side (on-demand manager)
	viewCfg := config.Default()
	viewMgr := session.NewManager(t.TempDir(), viewCfg, logger.With("side", "view"))
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = viewMgr.Close(dctx)
	}()
	viewMgr.OnServerConnected(ipc.ServerConnectedMsg{
		Type:                 ipc.TypeServerConnected,
		HandlerID:            1,
		Host:                 liveHost,
		Port:                 livePort,
		CapabilityExtensions: "FILETIME,STREAM_P2P",
		StreamP2P:            true,
		SelfNick:             "TS3SBChrView",
		ChannelID:            1,
	})

	// Verify on-demand: viewer companion must still be idle (disconnected) before opening viewer!
	if viewMgr.State().CompanionConnected {
		t.Fatalf("expected viewer companion to remain disconnected while idle in on_demand mode")
	}

	// 3. Publish real VP9 + WGC Borderless + WASAPI Opus stream.
	borderless := true
	if err := pub.Start(ctx, publisher.StartOptions{
		Name:        "Chromium Real Decode E2E",
		Source:      "screen",
		SourceID:    "monitor:0",
		AudioMode:   "system",
		Width:       1280,
		Height:      720,
		FPS:         30,
		BitrateKbps: 4000,
		HWEncode:    true,
		Borderless:  &borderless,
	}); err != nil {
		t.Fatalf("pub.Start: %v", err)
	}

	streamID := pub.Status().StreamID
	if streamID == "" {
		t.Fatal("published stream ID is empty")
	}
	t.Logf("Published VP9 stream id=%s; launching real WebView2 Chromium viewer with stats probe...", streamID)

	// 4. Test-only stats collector harness on same origin (ZERO changes to production UI assets!).
	var (
		statsMu     sync.Mutex
		latestStats chromiumDecodeStats
		wsMu        sync.Mutex
		activeWS    *websocket.Conn
	)
	sendWS := func(v any) {
		wsMu.Lock()
		defer wsMu.Unlock()
		if activeWS != nil {
			_ = activeWS.WriteJSON(v)
		}
	}
	viewMgr.SetWatchCallbacks(session.WatchCallbacks{
		OnCandidate: func(id string, cand stream.IceCandidate) {
			sendWS(map[string]any{"type": "watch_candidate", "stream_id": id, "candidate": cand})
		},
		OnClosed: func(id string, cause string, reason uint32) {
			sendWS(map[string]any{"type": "watch_closed", "stream_id": id, "cause": cause})
		},
	})

	upgrader := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	probeSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/report":
			var st chromiumDecodeStats
			if err := json.NewDecoder(r.Body).Decode(&st); err == nil {
				statsMu.Lock()
				latestStats = st
				statsMu.Unlock()
			}
			w.WriteHeader(http.StatusNoContent)
			return
		case "/ws":
			conn, err := upgrader.Upgrade(w, r, nil)
			if err != nil {
				return
			}
			wsMu.Lock()
			activeWS = conn
			wsMu.Unlock()
			defer func() {
				wsMu.Lock()
				if activeWS == conn {
					activeWS = nil
				}
				wsMu.Unlock()
				_ = conn.Close()
			}()
			for {
				_, raw, err := conn.ReadMessage()
				if err != nil {
					return
				}
				var msg struct {
					Type          string  `json:"type"`
					StreamID      string  `json:"stream_id"`
					SDP           string  `json:"sdp"`
					Candidate     string  `json:"candidate"`
					SDPMid        *string `json:"sdp_mid"`
					SDPMLineIndex *uint16 `json:"sdp_mline_index"`
				}
				if json.Unmarshal(raw, &msg) != nil {
					continue
				}
				switch msg.Type {
				case "watch":
					go func(id string) {
						offerSDP, _, err := viewMgr.StartWatch(ctx, id, "")
						if err != nil {
							sendWS(map[string]any{"type": "watch_error", "error": err.Error()})
							return
						}
						sendWS(map[string]any{"type": "watch_offer", "stream_id": id, "sdp": offerSDP})
					}(msg.StreamID)
				case "watch_answer":
					_ = viewMgr.SendWatchAnswer(ctx, msg.StreamID, msg.SDP)
				case "watch_candidate":
					_ = viewMgr.SendWatchCandidate(ctx, msg.StreamID, stream.IceCandidate{
						Candidate:     msg.Candidate,
						SDPMid:        msg.SDPMid,
						SDPMLineIndex: msg.SDPMLineIndex,
					})
				}
			}
		default:
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			fmt.Fprintf(w, `<!doctype html><html><body>
<video id="v" autoplay muted playsinline style="width:640px;height:360px"></video>
<script>
const ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws');
const streamID = %q;
let pc = null;
const mediaStream = new MediaStream();
const videoEl = document.getElementById('v');
videoEl.srcObject = mediaStream;
let lastErr = '';

function report(obj) {
  fetch('/report', {method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify(obj)}).catch(()=>{});
}

ws.onopen = () => { ws.send(JSON.stringify({type:'watch', stream_id:streamID})); };
ws.onerror = () => { lastErr = 'ws_error'; };
ws.onmessage = async (ev) => {
  const msg = JSON.parse(ev.data);
  if (msg.type === 'watch_error') {
    lastErr = msg.error || 'watch_error';
    report({last_error: lastErr});
  } else if (msg.type === 'watch_offer') {
    try {
      pc = new RTCPeerConnection({iceServers:[]});
      pc.ontrack = (e) => {
        mediaStream.addTrack(e.track);
        videoEl.play().catch(()=>{});
      };
      pc.onicecandidate = (e) => {
        if (e.candidate) {
          ws.send(JSON.stringify({
            type: 'watch_candidate',
            stream_id: streamID,
            candidate: e.candidate.candidate,
            sdp_mid: e.candidate.sdpMid,
            sdp_mline_index: e.candidate.sdpMLineIndex
          }));
        }
      };
      await pc.setRemoteDescription({type:'offer', sdp:msg.sdp});
      const ans = await pc.createAnswer();
      await pc.setLocalDescription(ans);
      ws.send(JSON.stringify({type:'watch_answer', stream_id:streamID, sdp:ans.sdp}));
    } catch (err) {
      lastErr = String(err);
      report({last_error: lastErr});
    }
  } else if (msg.type === 'watch_candidate' && pc && msg.candidate && msg.candidate.candidate) {
    pc.addIceCandidate({
      candidate: msg.candidate.candidate,
      sdpMid: msg.candidate.sdp_mid,
      sdpMLineIndex: msg.candidate.sdp_mline_index
    }).catch(()=>{});
  }
};

setInterval(async () => {
  if (!pc) return;
  const stats = await pc.getStats();
  const codecs = {};
  stats.forEach((r) => { if (r.type === 'codec') codecs[r.id] = r.mimeType || ''; });
  const out = {
    ice_state: pc.iceConnectionState || '',
    conn_state: pc.connectionState || '',
    video_el_width: videoEl.videoWidth || 0,
    video_el_height: videoEl.videoHeight || 0,
    last_error: lastErr
  };
  stats.forEach((r) => {
    if (r.type === 'inbound-rtp' && r.kind === 'video') {
      out.video_packets_received = r.packetsReceived || 0;
      out.video_bytes_received = r.bytesReceived || 0;
      out.frames_received = r.framesReceived || 0;
      out.frames_decoded = r.framesDecoded || 0;
      out.frames_dropped = r.framesDropped || 0;
      out.key_frames_decoded = r.keyFramesDecoded || 0;
      out.frame_width = r.frameWidth || 0;
      out.frame_height = r.frameHeight || 0;
      out.video_codec_mime = codecs[r.codecId] || '';
      out.decoder_impl = r.decoderImplementation || '';
    }
    if (r.type === 'inbound-rtp' && r.kind === 'audio') {
      out.audio_packets_received = r.packetsReceived || 0;
      out.audio_bytes_received = r.bytesReceived || 0;
    }
  });
  report(out);
}, 250);
</script></body></html>`, streamID)
		}
	}))
	defer probeSrv.Close()

	tmpRoot := t.TempDir()
	userDataDir := filepath.Join(tmpRoot, "webview2_udf")
	logFile := filepath.Join(tmpRoot, "viewer.log")

	job, proc := startViewerInKillOnCloseJob(t, viewerExe, []string{
		"--no-dialog",
		"--hidden",
		"--isolated",
		"--user-data-dir", userDataDir,
		"--log-file", logFile,
		probeSrv.URL + "/",
	})
	defer func() {
		_ = syscall.CloseHandle(job)
		_, _ = syscall.WaitForSingleObject(proc, 5000)
		_ = syscall.CloseHandle(proc)
	}()

	// Wait up to 20s for real Chromium WebView2 libwebrtc to connect AND decode >= 10 VP9 frames!
	deadline := time.Now().Add(20 * time.Second)
	decodedOK := false
	for time.Now().Before(deadline) {
		if waitRes, _ := syscall.WaitForSingleObject(proc, 0); waitRes == syscall.WAIT_OBJECT_0 {
			b, _ := os.ReadFile(logFile)
			t.Fatalf("viewer exited early:\n%s", string(b))
		}
		statsMu.Lock()
		cs := latestStats
		statsMu.Unlock()
		if cs.FramesDecoded >= 10 && cs.FrameWidth == 1280 && cs.FrameHeight == 720 && cs.AudioPacketsReceived >= 10 {
			decodedOK = true
			break
		}
		time.Sleep(200 * time.Millisecond)
	}

	statsMu.Lock()
	cs := latestStats
	statsMu.Unlock()
	pubSt := pub.Status()
	logBytes, _ := os.ReadFile(logFile)
	logStr := string(logBytes)

	t.Logf("CHROMIUM LIBWEBRTC STATS: ice=%s conn=%s codec=%s decoder=%q vPkts=%d vBytes=%d framesRx=%d framesDecoded=%d framesDropped=%d keyFramesDecoded=%d frame=%dx%d videoEl=%dx%d aPkts=%d aBytes=%d err=%q",
		cs.ICEState, cs.ConnState, cs.VideoCodecMime, cs.DecoderImpl,
		cs.VideoPacketsReceived, cs.VideoBytesReceived,
		cs.FramesReceived, cs.FramesDecoded, cs.FramesDropped, cs.KeyFramesDecoded,
		cs.FrameWidth, cs.FrameHeight, cs.VideoElementWidth, cs.VideoElementHeight,
		cs.AudioPacketsReceived, cs.AudioBytesReceived, cs.LastError)

	if !decodedOK {
		t.Fatalf("Chromium libwebrtc DID NOT DECODE VP9 video frames! stats=%+v pub=%+v\nviewer.log:\n%s", cs, pubSt, logStr)
	}
	if !strings.Contains(pubSt.Encoder, "VP9") {
		t.Errorf("expected libvpx VP9 encoder for TS6 interop, got %+v", pubSt)
	}
	if !pubSt.BorderlessActive {
		t.Errorf("expected WGC borderless active, got status=%q", pubSt.BorderlessStatus)
	}
	if strings.Contains(logStr, "ERROR ") {
		t.Errorf("unexpected ERROR in viewer.log:\n%s", logStr)
	}
}
