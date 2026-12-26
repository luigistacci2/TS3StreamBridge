package publisher

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/honeybbq/teamspeak-go/stream"
	"github.com/pion/interceptor"
	"github.com/pion/rtcp"
	"github.com/pion/webrtc/v4"
	"github.com/pion/webrtc/v4/pkg/media"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/sdp"
	"ts3streambridge-backend/internal/session"
)

const captureBinaryName = "ts3streambridge-capture.exe"

// MonitorSource describes an available Windows display.
type MonitorSource struct {
	ID      string `json:"id"`
	Name    string `json:"name"`
	Width   int    `json:"width"`
	Height  int    `json:"height"`
	Primary bool   `json:"primary"`
}

// WindowSource describes an available top-level Windows application window.
type WindowSource struct {
	ID      string `json:"id"`
	HWND    uint64 `json:"hwnd"`
	PID     uint32 `json:"pid"`
	Title   string `json:"title"`
	Process string `json:"process"`
	Width   int    `json:"width"`
	Height  int    `json:"height"`
}

// SourcesResponse matches the JSON printed by ts3streambridge-capture.exe --list-sources.
type SourcesResponse struct {
	HWEncoderAvailable bool            `json:"hw_encoder_available"`
	HWEncoderName      string          `json:"hw_encoder_name"`
	Monitors           []MonitorSource `json:"monitors"`
	Windows            []WindowSource  `json:"windows"`
}

// StartOptions configures a published TS6 stream.
type StartOptions struct {
	Name            string `json:"name"`
	Source          string `json:"source"`                    // "screen" | "window"
	SourceID        string `json:"source_id"`                 // "monitor:0" | "window:<hwnd>"
	AudioMode       string `json:"audio_mode"` // "none" | "system" | "app"
	AudioPID        uint32 `json:"audio_pid"`  // optional PID for "app" mode
	ExcludeAudioPID uint32 `json:"-"`          // internal/test override PID tree to exclude from loopback (defaults to TS3 parent PID)
	Width           int    `json:"width"`                     // 1280, 1920, 2560, 3840
	Height          int    `json:"height"`                    // 720, 1080, 1440, 2160
	FPS             int    `json:"fps"`                       // 30 or 60
	BitrateKbps     int    `json:"bitrate_kbps"`              // 1000..25000
	HWEncode        bool   `json:"hw_encode"`
	Borderless      *bool  `json:"borderless,omitempty"`
	Codec           string `json:"codec,omitempty"` // "vp9" (default, native TS6), "vp8", or "h264"
}

// PublishStatus reports current publisher state for UI telemetry.
type PublishStatus struct {
	Active           bool   `json:"active"`
	StreamID         string `json:"stream_id"`
	Name             string `json:"name"`
	Encoder          string `json:"encoder"`
	HWEncoded        bool   `json:"hw_encoded"`
	Width            int    `json:"width"`
	Height           int    `json:"height"`
	FPS              int    `json:"fps"`
	BitrateKbps      int    `json:"bitrate_kbps"`
	AudioMode        string `json:"audio_mode"`
	ViewerCount      int    `json:"viewer_count"`
	BorderlessActive bool   `json:"borderless_active"`
	BorderlessStatus string `json:"borderless_status,omitempty"`
}

type viewerSession struct {
	pc   *webrtc.PeerConnection
	peer *stream.ViewerPeer

	mu           sync.Mutex
	closed       bool
	remoteSet    bool
	pendingCands []webrtc.ICECandidateInit
	cancelTrick  context.CancelFunc
}

func (vs *viewerSession) closeOnce() {
	vs.mu.Lock()
	if vs.closed {
		vs.mu.Unlock()
		return
	}
	vs.closed = true
	cancel := vs.cancelTrick
	pc := vs.pc
	vs.mu.Unlock()

	if cancel != nil {
		cancel()
	}
	if pc != nil {
		pc.OnICECandidate(nil)
		_ = pc.Close()
	}
}

// Publisher manages ts3streambridge-capture.exe and a 1-to-N single-encode Pion WebRTC v4
// fanout over TeamSpeak 6 STREAM_P2P.
type Publisher struct {
	pluginDir      string
	explicitBinary string
	mgr            *session.Manager
	logger         *slog.Logger
	onStatus       func(PublishStatus)

	// opMu serializes Start and Stop calls so overlapping requests never leak processes/streams.
	opMu sync.Mutex

	mu              sync.Mutex
	excludeAudioPID uint32
	gen             uint64
	active     bool
	pub        *stream.Published
	cmd        *exec.Cmd
	cmdDone    chan struct{}
	stdin      io.WriteCloser
	stdinMu    sync.Mutex
	cancelRun  context.CancelFunc
	videoTrack *webrtc.TrackLocalStaticSample
	audioTrack *webrtc.TrackLocalStaticSample
	webrtcAPI  *webrtc.API
	viewers    map[uint16]*viewerSession
	status     PublishStatus
}

// New creates a Publisher tied to mgr.
func New(pluginDir, explicitBinary string, mgr *session.Manager, logger *slog.Logger) *Publisher {
	if logger == nil {
		logger = slog.New(slog.DiscardHandler)
	}
	return &Publisher{
		pluginDir:      pluginDir,
		explicitBinary: explicitBinary,
		mgr:            mgr,
		logger:         logger,
		viewers:        make(map[uint16]*viewerSession),
	}
}

// SetExcludeAudioPID sets the default Windows process tree PID (normally TeamSpeak 3's
// PID from TS3SB_PARENT_PID) whose audio output is excluded from system loopback capture
// to prevent voice echo when streaming between TS3 users.
func (p *Publisher) SetExcludeAudioPID(pid uint32) {
	p.mu.Lock()
	p.excludeAudioPID = pid
	p.mu.Unlock()
}

// OnStatus registers a callback invoked when publish status or viewer count changes.
func (p *Publisher) OnStatus(fn func(PublishStatus)) {
	p.mu.Lock()
	p.onStatus = fn
	p.mu.Unlock()
}

// Status returns a snapshot of the current publish state.
func (p *Publisher) Status() PublishStatus {
	p.mu.Lock()
	defer p.mu.Unlock()
	st := p.status
	st.ViewerCount = len(p.viewers)
	return st
}

func (p *Publisher) resolveCaptureExe() string {
	exe, _ := os.Executable()
	return resolveCaptureExeFrom(p.explicitBinary, p.pluginDir, exe)
}

func resolveCaptureExeFrom(explicitBinary, pluginDir, backendExe string) string {
	candidates := make([]string, 0, 6)
	add := func(cand string) {
		if cand == "" {
			return
		}
		cand = filepath.Clean(cand)
		for _, existing := range candidates {
			if existing == cand {
				return
			}
		}
		candidates = append(candidates, cand)
	}

	if explicitBinary != "" {
		if abs, err := filepath.Abs(explicitBinary); err == nil {
			add(abs)
		} else {
			add(explicitBinary)
		}
	}
	if backendExe != "" && filepath.IsAbs(backendExe) {
		exeDir := filepath.Dir(backendExe)
		add(filepath.Join(exeDir, captureBinaryName))
		add(filepath.Join(exeDir, "..", "capture", captureBinaryName))
	}
	if pluginDir != "" && filepath.IsAbs(pluginDir) {
		add(filepath.Join(pluginDir, captureBinaryName))
		add(filepath.Join(pluginDir, "ts3streambridge_win64", captureBinaryName))
		add(filepath.Join(pluginDir, "ts3streambridge", captureBinaryName))
	}
	for _, c := range candidates {
		if st, err := os.Stat(c); err == nil && !st.IsDir() {
			return c
		}
	}
	return ""
}

func buildCaptureArgs(srcType, sourceID, codec string, opts StartOptions, borderless bool, excludeAudioPID uint32) []string {
	hwFlag := "0"
	if opts.HWEncode {
		hwFlag = "1"
	}
	borderlessFlag := "0"
	if borderless {
		borderlessFlag = "1"
	}
	args := []string{
		"--source-type", srcType,
		"--source-id", sourceID,
		"--codec", codec,
		"--width", strconv.Itoa(opts.Width),
		"--height", strconv.Itoa(opts.Height),
		"--fps", strconv.Itoa(opts.FPS),
		"--bitrate-kbps", strconv.Itoa(opts.BitrateKbps),
		"--hw-encode", hwFlag,
		"--borderless", borderlessFlag,
		"--audio-mode", opts.AudioMode,
	}
	if opts.AudioMode != "none" {
		if opts.AudioPID > 0 {
			args = append(args, "--audio-pid", strconv.FormatUint(uint64(opts.AudioPID), 10))
		}
		if excludeAudioPID > 0 {
			args = append(args, "--exclude-pid", strconv.FormatUint(uint64(excludeAudioPID), 10))
		}
	}
	return args
}

// ListSources executes ts3streambridge-capture.exe --list-sources and returns all displays, windows, and HW encoder status.
func (p *Publisher) ListSources(ctx context.Context) (SourcesResponse, error) {
	exe := p.resolveCaptureExe()
	if exe == "" {
		return SourcesResponse{}, errors.New("ts3streambridge-capture.exe not found")
	}
	cctx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()
	cmd := exec.CommandContext(cctx, exe, "--list-sources")
	cmd.Dir = filepath.Dir(exe)
	hideCommandWindow(cmd)
	out, err := cmd.Output()
	if err != nil {
		return SourcesResponse{}, fmt.Errorf("list sources: %w", err)
	}
	var resp SourcesResponse
	if err := json.Unmarshal(out, &resp); err != nil {
		return SourcesResponse{}, fmt.Errorf("parse sources json: %w", err)
	}
	return resp, nil
}

// Start begins capturing, hardware-encoding, and publishing a TS6 stream.
func (p *Publisher) Start(ctx context.Context, opts StartOptions) error {
	p.opMu.Lock()
	defer p.opMu.Unlock()

	_ = p.stopLocked(ctx, 0)

	exe := p.resolveCaptureExe()
	if exe == "" {
		return errors.New("ts3streambridge-capture.exe not found")
	}

	doneActivity := p.mgr.BeginActivity()
	defer doneActivity()

	if err := p.mgr.EnsureConnected(ctx); err != nil {
		return fmt.Errorf("connect TS6 companion: %w", err)
	}
	streams := p.mgr.Streams()
	if streams == nil {
		return errors.New("TS6 streams subsystem not available")
	}

	if opts.Name == "" {
		opts.Name = "My Screen"
	}
	if opts.Width <= 0 || opts.Height <= 0 {
		opts.Width, opts.Height = 1920, 1080
	}
	opts.Width &^= 1
	opts.Height &^= 1
	if opts.FPS <= 0 {
		opts.FPS = 60
	}
	if opts.BitrateKbps <= 0 {
		opts.BitrateKbps = 6000
	}
	if opts.AudioMode == "" {
		opts.AudioMode = "none"
	}

	srcType := "monitor"
	tsSource := stream.SourceScreen
	if strings.EqualFold(opts.Source, "window") || strings.HasPrefix(opts.SourceID, "window:") {
		srcType = "window"
		tsSource = stream.SourceWindow
	}
	sourceID := opts.SourceID
	if sourceID == "" {
		sourceID = "monitor:0"
	}

	// Official TeamSpeak 6 Client 6.0.0-beta5.3 natively decodes VP9 (profile-id=0),
	// AV1, and VP8 (its InternalDecoderFactory rejects H264). Default to VP9 for
	// guaranteed official TS6 playback + sharp screen-content quality + HW VP9 decode.
	codec := normalizeCodec(opts.Codec)

	api, err := newPublisherWebRTCAPI(codec)
	if err != nil {
		return fmt.Errorf("init WebRTC API: %w", err)
	}
	videoTrack, audioTrack, err := createSharedTracks(codec)
	if err != nil {
		return fmt.Errorf("create shared tracks: %w", err)
	}

	borderless := p.mgr.Config().BorderlessCapture
	if opts.Borderless != nil {
		borderless = *opts.Borderless
	}
	excludeAudioPID := opts.ExcludeAudioPID
	if excludeAudioPID == 0 {
		p.mu.Lock()
		excludeAudioPID = p.excludeAudioPID
		p.mu.Unlock()
	}
	args := buildCaptureArgs(srcType, sourceID, codec, opts, borderless, excludeAudioPID)

	runCtx, cancelRun := context.WithCancel(context.Background())
	cmd := exec.CommandContext(runCtx, exe, args...)
	cmd.Dir = filepath.Dir(exe)
	hideCommandWindow(cmd)
	stdinPipe, err := cmd.StdinPipe()
	if err != nil {
		cancelRun()
		return fmt.Errorf("capture stdin pipe: %w", err)
	}
	stdoutPipe, err := cmd.StdoutPipe()
	if err != nil {
		cancelRun()
		return fmt.Errorf("capture stdout pipe: %w", err)
	}
	stderrPipe, err := cmd.StderrPipe()
	if err != nil {
		cancelRun()
		return fmt.Errorf("capture stderr pipe: %w", err)
	}
	if err := cmd.Start(); err != nil {
		cancelRun()
		return fmt.Errorf("start ts3streambridge-capture.exe: %w", err)
	}

	// Single waiter goroutine owns cmd.Wait() so it is never called twice.
	cmdDone := make(chan struct{})
	go func() {
		_ = cmd.Wait()
		close(cmdDone)
	}()

	bitrateBps := opts.BitrateKbps * 1000
	acc := stream.AccessibilityPublic
	pub, err := streams.Publish(ctx, stream.PublishOptions{
		Name:          opts.Name,
		Source:        &tsSource,
		Bitrate:       &bitrateBps,
		Accessibility: &acc,
		Audio:         opts.AudioMode != "none",
	})
	if err != nil {
		cancelRun()
		_ = stdinPipe.Close()
		select {
		case <-cmdDone:
		case <-time.After(2 * time.Second):
			if cmd.Process != nil {
				_ = cmd.Process.Kill()
			}
		}
		return fmt.Errorf("TS6 Publish: %w", err)
	}

	p.mu.Lock()
	p.gen++
	gen := p.gen
	p.active = true
	p.pub = pub
	p.cmd = cmd
	p.cmdDone = cmdDone
	p.stdin = stdinPipe
	p.cancelRun = cancelRun
	p.videoTrack = videoTrack
	p.audioTrack = audioTrack
	p.webrtcAPI = api
	p.viewers = make(map[uint16]*viewerSession)
	p.status = PublishStatus{
		Active:      true,
		StreamID:    string(pub.ID()),
		Name:        opts.Name,
		Width:       opts.Width,
		Height:      opts.Height,
		FPS:         opts.FPS,
		BitrateKbps: opts.BitrateKbps,
		AudioMode:   opts.AudioMode,
	}
	p.mu.Unlock()

	p.mgr.SetPublishingStreamID(string(pub.ID()))
	p.emitStatus()

	p.logger.Info("TS6 stream published",
		"stream_id", pub.ID(),
		"name", opts.Name,
		"source_type", srcType,
		"source_id", sourceID,
		"res", fmt.Sprintf("%dx%d@%d", opts.Width, opts.Height, opts.FPS),
		"bitrate_kbps", opts.BitrateKbps,
		"audio_mode", opts.AudioMode,
		"exclude_audio_pid", excludeAudioPID,
	)

	pub.OnRequest(func(req *stream.JoinRequest) {
		go p.handleJoinRequest(runCtx, gen, req)
	})
	pub.OnEnded(func(ev stream.EndedEvent) {
		p.logger.Info("published stream ended", "stream_id", pub.ID(), "cause", ev.Cause, "reason", ev.Reason)
		go func() {
			sctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
			defer cancel()
			_ = p.stopIfGen(sctx, gen)
		}()
	})

	go func() {
		sc := bufio.NewScanner(stderrPipe)
		for sc.Scan() {
			p.logger.Info("capture stderr", "line", sc.Text())
		}
	}()

	frameDur := time.Second / time.Duration(opts.FPS)
	go p.pumpFrames(runCtx, gen, stdoutPipe, videoTrack, audioTrack, frameDur)

	if opts.AudioMode == "none" {
		go p.pumpSilentOpus(runCtx, audioTrack)
	}

	return nil
}

// pumpSilentOpus sends occasional valid RFC 6716 Opus stereo silence frames when
// capturing without audio so strict TS6/libwebrtc receivers keep the audio clock active.
// Duration matches the 500ms wall-clock interval (RFC 7587 DTX spacing) so audio RTP
// timestamps advance in lockstep with video and never trigger A/V sync drift.
func (p *Publisher) pumpSilentOpus(ctx context.Context, audioTrack *webrtc.TrackLocalStaticSample) {
	// RFC 6716 stereo 20ms comfort/silence packet.
	silence := []byte{0xF8, 0xFF, 0xFE}
	ticker := time.NewTicker(500 * time.Millisecond)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			_ = audioTrack.WriteSample(media.Sample{
				Data:     silence,
				Duration: 500 * time.Millisecond,
			})
		}
	}
}

// SetBitrate updates the live H.264 encoder bitrate without restarting the stream.
func (p *Publisher) SetBitrate(kbps int) {
	if kbps < 250 || kbps > 50000 {
		return
	}
	p.sendCaptureCmd(fmt.Sprintf("BITRATE %d\n", kbps))
	p.mu.Lock()
	if p.active {
		p.status.BitrateKbps = kbps
	}
	p.mu.Unlock()
	p.emitStatus()
}

// RequestKeyframe asks the H.264 encoder for an immediate IDR frame with SPS/PPS.
func (p *Publisher) RequestKeyframe() {
	p.sendCaptureCmd("KEYFRAME\n")
}

func (p *Publisher) sendCaptureCmd(line string) {
	p.stdinMu.Lock()
	defer p.stdinMu.Unlock()
	p.mu.Lock()
	w := p.stdin
	p.mu.Unlock()
	if w != nil {
		_, _ = io.WriteString(w, line)
	}
}

// Stop tears down the capture process, all viewer PeerConnections, and the TS6 stream.
func (p *Publisher) Stop(ctx context.Context) error {
	p.opMu.Lock()
	defer p.opMu.Unlock()
	return p.stopLocked(ctx, 0)
}

func (p *Publisher) stopIfGen(ctx context.Context, gen uint64) error {
	p.opMu.Lock()
	defer p.opMu.Unlock()
	return p.stopLocked(ctx, gen)
}

// stopLocked stops the current stream if expectedGen == 0 or matches p.gen.
func (p *Publisher) stopLocked(ctx context.Context, expectedGen uint64) error {
	p.mu.Lock()
	if !p.active || (expectedGen != 0 && p.gen != expectedGen) {
		p.mu.Unlock()
		return nil
	}
	p.active = false
	pub := p.pub
	cmd := p.cmd
	cmdDone := p.cmdDone
	stdin := p.stdin
	cancelRun := p.cancelRun
	viewers := p.viewers
	p.pub = nil
	p.cmd = nil
	p.cmdDone = nil
	p.stdin = nil
	p.cancelRun = nil
	p.viewers = make(map[uint16]*viewerSession)
	p.status = PublishStatus{}
	p.mu.Unlock()

	if stdin != nil {
		p.stdinMu.Lock()
		_, _ = io.WriteString(stdin, "STOP\n")
		_ = stdin.Close()
		p.stdinMu.Unlock()
	}
	if cancelRun != nil {
		cancelRun()
	}
	if cmdDone != nil {
		select {
		case <-cmdDone:
		case <-time.After(2 * time.Second):
			if cmd != nil && cmd.Process != nil {
				_ = cmd.Process.Kill()
			}
			select {
			case <-cmdDone:
			case <-time.After(1 * time.Second):
			}
		}
	}

	for _, vs := range viewers {
		vs.closeOnce()
	}

	var stopErr error
	if pub != nil && !pub.Ended() {
		sctx, cancel := context.WithTimeout(context.WithoutCancel(ctx), 5*time.Second)
		stopErr = pub.Stop(sctx, stream.StopOptions{})
		cancel()
	}

	p.mgr.SetPublishingStreamID("")
	p.emitStatus()
	return stopErr
}

func (p *Publisher) emitStatus() {
	p.mu.Lock()
	fn := p.onStatus
	st := p.status
	st.ViewerCount = len(p.viewers)
	p.mu.Unlock()
	if fn != nil {
		fn(st)
	}
}

func (p *Publisher) pumpFrames(
	ctx context.Context,
	gen uint64,
	r io.Reader,
	videoTrack *webrtc.TrackLocalStaticSample,
	audioTrack *webrtc.TrackLocalStaticSample,
	defaultFrameDur time.Duration,
) {
	br := bufio.NewReaderSize(r, 256*1024)
	var lastVideoTsUs uint64
	var videoFrames, audioFrames uint64
	for {
		frame, err := ReadFrame(br)
		if err != nil {
			if ctx.Err() == nil && !errors.Is(err, io.EOF) {
				p.logger.Warn("capture frame read ended", "err", err)
			}
			break
		}
		switch frame.Kind {
		case KindVideoH264, KindVideoVP9, KindVideoVP8:
			dur := defaultFrameDur
			if lastVideoTsUs != 0 && frame.TimestampUs > lastVideoTsUs {
				delta := time.Duration(frame.TimestampUs-lastVideoTsUs) * time.Microsecond
				if delta >= 4*time.Millisecond && delta <= 250*time.Millisecond {
					dur = delta
				}
			}
			lastVideoTsUs = frame.TimestampUs
			if err := videoTrack.WriteSample(media.Sample{
				Data:     frame.Payload,
				Duration: dur,
			}); err != nil && !errors.Is(err, io.ErrClosedPipe) {
				p.logger.Debug("video WriteSample error", "err", err)
			} else {
				videoFrames++
				if videoFrames == 1 || videoFrames%300 == 0 {
					p.logger.Info("publisher video frames written",
						"frames", videoFrames,
						"last_bytes", len(frame.Payload),
						"keyframe", frame.Flags&FlagKeyframe != 0,
					)
				}
			}
		case KindAudioOpus:
			if err := audioTrack.WriteSample(media.Sample{
				Data:     frame.Payload,
				Duration: 20 * time.Millisecond,
			}); err != nil && !errors.Is(err, io.ErrClosedPipe) {
				p.logger.Debug("audio WriteSample error", "err", err)
			} else {
				audioFrames++
				if audioFrames == 1 {
					p.logger.Info("publisher audio frames started", "first_bytes", len(frame.Payload))
				}
			}
		case KindTelemetry:
			var tel struct {
				Event            string `json:"event"`
				Encoder          string `json:"encoder"`
				HWEncoded        bool   `json:"hw_encoded"`
				BorderlessActive bool   `json:"borderless_active"`
				BorderlessStatus string `json:"borderless_status"`
			}
			if json.Unmarshal(frame.Payload, &tel) == nil {
				p.mu.Lock()
				if p.active && p.gen == gen {
					if tel.Encoder != "" {
						p.status.Encoder = tel.Encoder
						p.status.HWEncoded = tel.HWEncoded
					}
					if tel.BorderlessStatus != "" {
						p.status.BorderlessActive = tel.BorderlessActive
						p.status.BorderlessStatus = tel.BorderlessStatus
					}
				}
				p.mu.Unlock()
				p.logger.Info("capture telemetry",
					"event", tel.Event,
					"encoder", tel.Encoder,
					"hw_encoded", tel.HWEncoded,
					"borderless_active", tel.BorderlessActive,
					"borderless_status", tel.BorderlessStatus,
				)
				p.emitStatus()
			}
		}
	}

	if ctx.Err() == nil {
		sctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
		_ = p.stopIfGen(sctx, gen)
		cancel()
	}
}

func (p *Publisher) removeViewer(gen uint64, clid uint16, vs *viewerSession) {
	vs.closeOnce()
	p.mu.Lock()
	changed := false
	if p.gen == gen && p.viewers[clid] == vs {
		delete(p.viewers, clid)
		changed = true
	}
	p.mu.Unlock()
	if changed {
		p.emitStatus()
	}
}

func (p *Publisher) handleJoinRequest(runCtx context.Context, gen uint64, req *stream.JoinRequest) {
	p.mu.Lock()
	active := p.active && p.gen == gen
	api := p.webrtcAPI
	videoTrack := p.videoTrack
	audioTrack := p.audioTrack
	p.mu.Unlock()

	if !active || api == nil {
		return
	}

	cfg := p.mgr.Config()
	if !cfg.AutoAcceptViewers {
		dctx, dcancel := context.WithTimeout(runCtx, 5*time.Second)
		_ = req.Deny(dctx, stream.DenyOptions{Reason: "Auto-accept disabled by host"})
		dcancel()
		p.logger.Info("denied viewer join request (auto_accept_viewers=false)",
			"viewer", req.Viewer().Nickname, "clid", req.Viewer().ClientID)
		return
	}

	pc, err := api.NewPeerConnection(defaultWebRTCConfig(cfg.ICEServers()))
	if err != nil {
		p.logger.Warn("publisher NewPeerConnection failed", "err", err)
		return
	}

	// Official TeamSpeak 6 client (6.0.0-beta5.3+) reconciles outbound/inbound streams
	// with slot=0 video (sendonly) and slot=1 audio (sendonly). Always offer BOTH video
	// first (mid:0) and audio second (mid:1) as strict sendonly transceivers.
	videoTransceiver, err := pc.AddTransceiverFromTrack(videoTrack, webrtc.RTPTransceiverInit{
		Direction: webrtc.RTPTransceiverDirectionSendonly,
	})
	if err != nil {
		_ = pc.Close()
		p.logger.Warn("publisher AddTransceiverFromTrack(video) failed", "err", err)
		return
	}
	audioTransceiver, err := pc.AddTransceiverFromTrack(audioTrack, webrtc.RTPTransceiverInit{
		Direction: webrtc.RTPTransceiverDirectionSendonly,
	})
	if err != nil {
		_ = pc.Close()
		p.logger.Warn("publisher AddTransceiverFromTrack(audio) failed", "err", err)
		return
	}

	go p.readSenderRTCP(videoTransceiver.Sender(), true)
	go p.readSenderRTCP(audioTransceiver.Sender(), false)

	trickCtx, cancelTrick := context.WithCancel(runCtx)
	gathered := make(chan webrtc.ICECandidateInit, 64)

	// Safe non-blocking candidate enqueue guarded by trickCtx (channel is never closed -> zero send-on-closed panic!).
	pc.OnICECandidate(func(c *webrtc.ICECandidate) {
		if c == nil || trickCtx.Err() != nil {
			return
		}
		select {
		case gathered <- c.ToJSON():
		case <-trickCtx.Done():
		default:
		}
	})

	offer, err := pc.CreateOffer(&webrtc.OfferOptions{
		OfferAnswerOptions: webrtc.OfferAnswerOptions{
			ICETricklingSupported: true,
		},
	})
	if err != nil {
		cancelTrick()
		_ = pc.Close()
		p.logger.Warn("publisher CreateOffer failed", "err", err)
		return
	}
	if err := pc.SetLocalDescription(offer); err != nil {
		cancelTrick()
		_ = pc.Close()
		p.logger.Warn("publisher SetLocalDescription failed", "err", err)
		return
	}

	offerSDP := offer.SDP
	if !sdp.FitsTS6Limit("respondjoinstreamrequest ", offerSDP) {
		offerSDP = sdp.TrimCodecs(offerSDP, []string{"VP9", "VP8", "H264"}, []string{"opus"})
	}
	if !sdp.HasAudioSection(offerSDP) {
		p.logger.Warn("publisher offer missing m=audio section!")
	}

	acceptCtx, cancel := context.WithTimeout(runCtx, 15*time.Second)
	viewerPeer, err := req.Accept(acceptCtx, offerSDP, stream.AcceptOptions{})
	cancel()
	if err != nil {
		cancelTrick()
		pc.OnICECandidate(nil)
		_ = pc.Close()
		p.logger.Warn("publisher Accept failed", "viewer_clid", req.Viewer().ClientID, "sdp_bytes", len(offerSDP), "err", err)
		return
	}

	vs := &viewerSession{pc: pc, peer: viewerPeer, cancelTrick: cancelTrick}
	clid := uint16(req.Viewer().ClientID)

	var oldViewer *viewerSession
	p.mu.Lock()
	if !p.active || p.gen != gen {
		p.mu.Unlock()
		vs.closeOnce()
		return
	}
	if old := p.viewers[clid]; old != nil {
		oldViewer = old
	}
	p.viewers[clid] = vs
	p.mu.Unlock()

	if oldViewer != nil {
		oldViewer.closeOnce()
	}
	p.emitStatus()

	p.logger.Info("accepted TS6 stream viewer",
		"viewer_clid", clid,
		"viewer_nick", req.Viewer().Nickname,
		"offer_bytes", len(offerSDP),
		"offer_summary", summarizeSDP(offerSDP),
	)

	pc.OnConnectionStateChange(func(st webrtc.PeerConnectionState) {
		p.logger.Info("publisher viewer peer state", "viewer_clid", clid, "state", st.String())
		if st == webrtc.PeerConnectionStateConnected {
			// DTLS/SRTP is now open: trigger immediate SPS+PPS+IDR + short follow-up keyframe.
			p.RequestKeyframe()
			time.AfterFunc(250*time.Millisecond, func() {
				if trickCtx.Err() == nil {
					p.RequestKeyframe()
				}
			})
		} else if st == webrtc.PeerConnectionStateFailed || st == webrtc.PeerConnectionStateClosed {
			go p.removeViewer(gen, clid, vs)
		}
	})

	pc.OnICEConnectionStateChange(func(st webrtc.ICEConnectionState) {
		p.logger.Info("publisher viewer ICE state", "viewer_clid", clid, "state", st.String())
		if st == webrtc.ICEConnectionStateConnected || st == webrtc.ICEConnectionStateCompleted {
			p.RequestKeyframe()
		} else if st == webrtc.ICEConnectionStateFailed || st == webrtc.ICEConnectionStateClosed {
			go p.removeViewer(gen, clid, vs)
		}
	})

	viewerPeer.OnAnswer(func(answerSDP string) {
		p.logger.Info("publisher received viewer SDP answer",
			"viewer_clid", clid,
			"answer_bytes", len(answerSDP),
			"answer_summary", summarizeSDP(answerSDP),
		)
		err := pc.SetRemoteDescription(webrtc.SessionDescription{
			Type: webrtc.SDPTypeAnswer,
			SDP:  answerSDP,
		})
		if err != nil {
			p.logger.Warn("publisher SetRemoteDescription failed", "viewer_clid", clid, "err", err)
			return
		}
		vs.mu.Lock()
		vs.remoteSet = true
		pending := vs.pendingCands
		vs.pendingCands = nil
		vs.mu.Unlock()

		for _, c := range pending {
			if addErr := pc.AddICECandidate(c); addErr != nil {
				p.logger.Debug("publisher buffered AddICECandidate error", "viewer_clid", clid, "err", addErr)
			}
		}
		p.RequestKeyframe()
	})

	viewerPeer.OnCandidate(func(c stream.IceCandidate) {
		init := webrtc.ICECandidateInit{
			Candidate:     c.Candidate,
			SDPMid:        c.SDPMid,
			SDPMLineIndex: c.SDPMLineIndex,
		}
		vs.mu.Lock()
		if !vs.remoteSet {
			vs.pendingCands = append(vs.pendingCands, init)
			vs.mu.Unlock()
			return
		}
		vs.mu.Unlock()
		_ = pc.AddICECandidate(init)
	})

	viewerPeer.OnClosed(func(ev stream.PeerClosedEvent) {
		p.logger.Info("publisher viewer closed", "viewer_clid", clid, "cause", ev.Cause)
		go p.removeViewer(gen, clid, vs)
	})

	// Trickle local ICE candidates to viewer until trickCtx is cancelled.
	go func() {
		for {
			select {
			case <-trickCtx.Done():
				return
			case c := <-gathered:
				cctx, ccancel := context.WithTimeout(trickCtx, 5*time.Second)
				err := viewerPeer.SendCandidate(cctx, stream.IceCandidate{
					Candidate:     c.Candidate,
					SDPMid:        c.SDPMid,
					SDPMLineIndex: c.SDPMLineIndex,
				}, stream.SignalOptions{})
				ccancel()
				if err != nil && errors.Is(err, stream.ErrClosed) {
					return
				}
			}
		}
	}()
}

func (p *Publisher) readSenderRTCP(sender *webrtc.RTPSender, isVideo bool) {
	if sender == nil {
		return
	}
	var rrLogged bool
	for {
		pkts, _, err := sender.ReadRTCP()
		if err != nil {
			return
		}
		if !isVideo {
			continue
		}
		for _, pkt := range pkts {
			switch r := pkt.(type) {
			case *rtcp.PictureLossIndication, *rtcp.FullIntraRequest:
				p.logger.Info("publisher received video keyframe RTCP request", "type", fmt.Sprintf("%T", pkt))
				p.RequestKeyframe()
			case *rtcp.ReceiverReport:
				if !rrLogged && len(r.Reports) > 0 {
					rrLogged = true
					rep := r.Reports[0]
					p.logger.Info("publisher received first video RTCP ReceiverReport",
						"ssrc", rep.SSRC,
						"last_seq", rep.LastSequenceNumber,
						"total_lost", rep.TotalLost,
						"jitter", rep.Jitter,
					)
				}
			}
		}
	}
}

func summarizeSDP(raw string) string {
	var parts []string
	for _, line := range strings.Split(strings.ReplaceAll(raw, "\r\n", "\n"), "\n") {
		if strings.HasPrefix(line, "m=") ||
			strings.HasPrefix(line, "a=group:") ||
			strings.HasPrefix(line, "a=mid:") ||
			strings.HasPrefix(line, "a=sendonly") ||
			strings.HasPrefix(line, "a=recvonly") ||
			strings.HasPrefix(line, "a=sendrecv") ||
			strings.HasPrefix(line, "a=inactive") ||
			strings.HasPrefix(line, "a=cryptex") ||
			strings.HasPrefix(line, "a=ice-options:") ||
			strings.HasPrefix(line, "a=rtpmap:") {
			parts = append(parts, line)
		}
	}
	return strings.Join(parts, " | ")
}

const sdesMidHeaderExtURI = "urn:ietf:params:rtp-hdrext:sdes:mid"

func normalizeCodec(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "vp8":
		return "vp8"
	case "h264":
		return "h264"
	default:
		return "vp9"
	}
}

func newPublisherWebRTCAPI(codec string) (*webrtc.API, error) {
	codec = normalizeCodec(codec)
	m := &webrtc.MediaEngine{}
	if err := m.RegisterCodec(webrtc.RTPCodecParameters{
		RTPCodecCapability: webrtc.RTPCodecCapability{
			MimeType:    webrtc.MimeTypeOpus,
			ClockRate:   48000,
			Channels:    2,
			SDPFmtpLine: "minptime=10;useinbandfec=1",
		},
		PayloadType: 111,
	}, webrtc.RTPCodecTypeAudio); err != nil {
		return nil, err
	}

	videoFeedback := []webrtc.RTCPFeedback{
		{Type: "goog-remb"},
		{Type: "ccm", Parameter: "fir"},
		{Type: "nack"},
		{Type: "nack", Parameter: "pli"},
	}

	type rtxBinding struct {
		primaryPT webrtc.PayloadType
		rtxPT     webrtc.PayloadType
	}
	var rtxBindings []rtxBinding

	switch codec {
	case "vp9":
		// Match official TeamSpeak 6 Client 6.0.0-beta5.3's primary video codec (PT 98 VP9 profile-id=0, PT 99 RTX).
		if err := m.RegisterCodec(webrtc.RTPCodecParameters{
			RTPCodecCapability: webrtc.RTPCodecCapability{
				MimeType:     webrtc.MimeTypeVP9,
				ClockRate:    90000,
				SDPFmtpLine:  "profile-id=0",
				RTCPFeedback: videoFeedback,
			},
			PayloadType: 98,
		}, webrtc.RTPCodecTypeVideo); err != nil {
			return nil, err
		}
		rtxBindings = append(rtxBindings, rtxBinding{primaryPT: 98, rtxPT: 99})

	case "vp8":
		if err := m.RegisterCodec(webrtc.RTPCodecParameters{
			RTPCodecCapability: webrtc.RTPCodecCapability{
				MimeType:     webrtc.MimeTypeVP8,
				ClockRate:    90000,
				RTCPFeedback: videoFeedback,
			},
			PayloadType: 96,
		}, webrtc.RTPCodecTypeVideo); err != nil {
			return nil, err
		}
		rtxBindings = append(rtxBindings, rtxBinding{primaryPT: 96, rtxPT: 97})

	case "h264":
		h264Profiles := []struct {
			pt    webrtc.PayloadType
			rtxPT webrtc.PayloadType
			fmtp  string
		}{
			{102, 103, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f"},
			{104, 105, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f"},
			{106, 107, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f"},
			{112, 113, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64001f"},
		}
		for _, hp := range h264Profiles {
			if err := m.RegisterCodec(webrtc.RTPCodecParameters{
				RTPCodecCapability: webrtc.RTPCodecCapability{
					MimeType:     webrtc.MimeTypeH264,
					ClockRate:    90000,
					SDPFmtpLine:  hp.fmtp,
					RTCPFeedback: videoFeedback,
				},
				PayloadType: hp.pt,
			}, webrtc.RTPCodecTypeVideo); err != nil {
				return nil, err
			}
			rtxBindings = append(rtxBindings, rtxBinding{primaryPT: hp.pt, rtxPT: hp.rtxPT})
		}
	}

	// Register sdes:mid on BOTH video and audio for Unified Plan BUNDLE compliance.
	if err := m.RegisterHeaderExtension(
		webrtc.RTPHeaderExtensionCapability{URI: sdesMidHeaderExtURI},
		webrtc.RTPCodecTypeVideo,
	); err != nil {
		return nil, err
	}
	if err := m.RegisterHeaderExtension(
		webrtc.RTPHeaderExtensionCapability{URI: sdesMidHeaderExtURI},
		webrtc.RTPCodecTypeAudio,
	); err != nil {
		return nil, err
	}

	i := &interceptor.Registry{}
	if err := webrtc.RegisterDefaultInterceptors(m, i); err != nil {
		return nil, err
	}

	// Register video/rtx AFTER RegisterDefaultInterceptors so Pion does NOT attach
	// RFC-4588-invalid a=rtcp-fb lines (nack/pli/transport-cc) to RTX payload types.
	for _, rb := range rtxBindings {
		if err := m.RegisterCodec(webrtc.RTPCodecParameters{
			RTPCodecCapability: webrtc.RTPCodecCapability{
				MimeType:    webrtc.MimeTypeRTX,
				ClockRate:   90000,
				SDPFmtpLine: fmt.Sprintf("apt=%d", rb.primaryPT),
			},
			PayloadType: rb.rtxPT,
		}, webrtc.RTPCodecTypeVideo); err != nil {
			return nil, err
		}
	}

	return webrtc.NewAPI(
		webrtc.WithMediaEngine(m),
		webrtc.WithInterceptorRegistry(i),
	), nil
}

func createSharedTracks(codec string) (*webrtc.TrackLocalStaticSample, *webrtc.TrackLocalStaticSample, error) {
	codec = normalizeCodec(codec)
	var videoCap webrtc.RTPCodecCapability
	switch codec {
	case "vp9":
		videoCap = webrtc.RTPCodecCapability{
			MimeType:    webrtc.MimeTypeVP9,
			ClockRate:   90000,
			SDPFmtpLine: "profile-id=0",
		}
	case "vp8":
		videoCap = webrtc.RTPCodecCapability{
			MimeType:  webrtc.MimeTypeVP8,
			ClockRate: 90000,
		}
	default:
		videoCap = webrtc.RTPCodecCapability{
			MimeType:  webrtc.MimeTypeH264,
			ClockRate: 90000,
		}
	}

	videoTrack, err := webrtc.NewTrackLocalStaticSample(videoCap, "video", "ts3streambridge")
	if err != nil {
		return nil, nil, err
	}
	audioTrack, err := webrtc.NewTrackLocalStaticSample(
		webrtc.RTPCodecCapability{
			MimeType:    webrtc.MimeTypeOpus,
			ClockRate:   48000,
			Channels:    2,
			SDPFmtpLine: "minptime=10;useinbandfec=1",
		},
		"audio",
		"ts3streambridge",
	)
	if err != nil {
		return nil, nil, err
	}
	return videoTrack, audioTrack, nil
}

func defaultWebRTCConfig(ice []config.ICEServerJSON) webrtc.Configuration {
	servers := make([]webrtc.ICEServer, 0, len(ice))
	for _, s := range ice {
		servers = append(servers, webrtc.ICEServer{
			URLs:           s.URLs,
			Username:       s.Username,
			Credential:     s.Credential,
			CredentialType: webrtc.ICECredentialTypePassword,
		})
	}
	if len(servers) == 0 {
		servers = []webrtc.ICEServer{
			{URLs: []string{"stun:stun.l.google.com:19302", "stun:stun1.l.google.com:19302"}},
		}
	}
	return webrtc.Configuration{
		ICEServers:                servers,
		BundlePolicy:              webrtc.BundlePolicyMaxBundle,
		RTPHeaderEncryptionPolicy: webrtc.RTPHeaderEncryptionPolicyDisable,
	}
}
