//go:build windows

package publisher

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/pion/rtp/codecs"
	"github.com/pion/rtp/codecs/vp9"
)

func resolveBuiltCaptureExe(t *testing.T) string {
	t.Helper()
	exe, err := filepath.Abs(filepath.Join("..", "..", "..", "build", "capture", "ts3streambridge-capture.exe"))
	if err != nil {
		t.Fatalf("abs capture exe: %v", err)
	}
	if _, err := os.Stat(exe); err != nil {
		t.Skipf("ts3streambridge-capture.exe not built at %s (%v); run scripts/build.ps1 first", exe, err)
	}
	return exe
}

// TestRealVP9Capture_RFC9628Payloading verifies that real libvpx VP9 frames emitted by
// ts3streambridge-capture.exe parse cleanly with Pion's vp9.Header.Unmarshal (Profile 0, exact
// 1280x720 dimensions on keyframes), honor on-demand KEYFRAME requests over stdin, and
// round-trip through Pion's RFC 9628 VP9Payloader and VP9Packet depacketizer with zero
// dropped frames.
func TestRealVP9Capture_RFC9628Payloading(t *testing.T) {
	if os.Getenv("TS3SB_SKIP_HARDWARE_TESTS") == "1" {
		t.Skip("Skipping GPU/WGC monitor capture test (TS3SB_SKIP_HARDWARE_TESTS=1)")
	}
	exe := resolveBuiltCaptureExe(t)

	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()

	cmd := exec.CommandContext(ctx, exe,
		"--codec", "vp9",
		"--source-type", "monitor",
		"--source-id", "monitor:0",
		"--width", "1280",
		"--height", "720",
		"--fps", "30",
		"--bitrate-kbps", "4000",
		"--audio-mode", "none",
		"--borderless", "1",
	)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		t.Fatalf("StdinPipe: %v", err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatalf("StdoutPipe: %v", err)
	}
	var stderrBuf strings.Builder
	cmd.Stderr = &stderrBuf

	if err := cmd.Start(); err != nil {
		t.Fatalf("cmd.Start: %v", err)
	}
	waited := false
	t.Cleanup(func() {
		if !waited {
			_, _ = io.WriteString(stdin, "STOP\n")
			_ = stdin.Close()
			cancel()
			_ = cmd.Wait()
		}
	})

	payloader := &codecs.VP9Payloader{}
	br := bufio.NewReaderSize(stdout, 256*1024)

	var (
		totalFrames   int
		keyframes     int
		totalRTPPkts  int
		encoderName   string
		sentForceKF   bool
		sentStop      bool
	)

	for {
		frame, err := ReadFrame(br)
		if err != nil {
			if err == io.EOF {
				break
			}
			t.Fatalf("ReadFrame after %d frames: %v", totalFrames, err)
		}

		switch frame.Kind {
		case KindTelemetry:
			var tel struct {
				Event   string `json:"event"`
				Encoder string `json:"encoder"`
			}
			if json.Unmarshal(frame.Payload, &tel) == nil && tel.Encoder != "" {
				encoderName = tel.Encoder
			}
		case KindVideoVP9:
			var hdr vp9.Header
			if err := hdr.Unmarshal(frame.Payload); err != nil {
				t.Fatalf("frame %d (%d bytes, kf=%v): vp9.Header.Unmarshal failed: %v",
					totalFrames, len(frame.Payload), frame.IsKeyframe(), err)
			}
			if hdr.Profile != 0 {
				t.Fatalf("frame %d: expected VP9 Profile 0 for TS6 interop, got profile=%d", totalFrames, hdr.Profile)
			}
			if hdr.ShowExistingFrame {
				t.Fatalf("frame %d: unexpected VP9 ShowExistingFrame (altref/superframe) in zero-lag realtime stream", totalFrames)
			}
			isKF := !hdr.NonKeyFrame
			if isKF != frame.IsKeyframe() {
				t.Fatalf("frame %d: bitstream keyframe=%v != T3SB FlagKeyframe=%v", totalFrames, isKF, frame.IsKeyframe())
			}
			if isKF {
				keyframes++
				if hdr.Width() != 1280 || hdr.Height() != 720 {
					t.Fatalf("keyframe %d: unexpected bitstream size %dx%d (want 1280x720)",
						keyframes, hdr.Width(), hdr.Height())
				}
			}

			rtpPayloads := payloader.Payload(1200, frame.Payload)
			if len(rtpPayloads) == 0 {
				t.Fatalf("frame %d (%d bytes, kf=%v): Pion VP9Payloader dropped frame (0 RTP packets)",
					totalFrames, len(frame.Payload), isKF)
			}
			for idx, rp := range rtpPayloads {
				var vp9Pkt codecs.VP9Packet
				if _, err := vp9Pkt.Unmarshal(rp); err != nil {
					t.Fatalf("frame %d pkt %d: VP9Packet.Unmarshal failed: %v", totalFrames, idx, err)
				}
				if !vp9Pkt.I {
					t.Fatalf("frame %d pkt %d: expected PictureID (I=1)", totalFrames, idx)
				}
				if idx == 0 && !vp9Pkt.B {
					t.Fatalf("frame %d pkt 0: expected B=1", totalFrames)
				}
				if idx == len(rtpPayloads)-1 && !vp9Pkt.E {
					t.Fatalf("frame %d last pkt: expected E=1", totalFrames)
				}
				if isKF && idx == 0 {
					if vp9Pkt.P {
						t.Fatalf("keyframe %d pkt 0: expected P=0", keyframes)
					}
					if !vp9Pkt.V || len(vp9Pkt.Width) == 0 || vp9Pkt.Width[0] != 1280 || vp9Pkt.Height[0] != 720 {
						t.Fatalf("keyframe %d pkt 0: expected RFC 9628 SS V=1 1280x720, got V=%v W=%v H=%v",
							keyframes, vp9Pkt.V, vp9Pkt.Width, vp9Pkt.Height)
					}
				}
				if !isKF && !vp9Pkt.P {
					t.Fatalf("interframe %d pkt %d: expected P=1", totalFrames, idx)
				}
			}
			totalRTPPkts += len(rtpPayloads)
			totalFrames++

			if totalFrames == 10 && !sentForceKF {
				sentForceKF = true
				_, _ = io.WriteString(stdin, "KEYFRAME\n")
			}
			if totalFrames >= 25 && !sentStop {
				sentStop = true
				_, _ = io.WriteString(stdin, "STOP\n")
				_ = stdin.Close()
			}
		}
	}

	waited = true
	if err := cmd.Wait(); err != nil {
		t.Fatalf("capture exited with error: %v\nstderr:\n%s", err, stderrBuf.String())
	}
	if !strings.Contains(encoderName, "VP9") {
		t.Fatalf("expected VP9 telemetry encoder name, got %q", encoderName)
	}
	if totalFrames < 25 {
		t.Fatalf("expected >= 25 VP9 frames, got %d", totalFrames)
	}
	if keyframes < 2 {
		t.Fatalf("expected >= 2 VP9 keyframes (initial + forced KEYFRAME), got %d", keyframes)
	}
	if !strings.Contains(stderrBuf.String(), "enc_fails=0") {
		t.Errorf("expected enc_fails=0 in capture stderr:\n%s", stderrBuf.String())
	}
	t.Logf("VP9 RFC 9628 PAYLOAD PASS: encoder=%q frames=%d keyframes=%d rtp_packets=%d",
		encoderName, totalFrames, keyframes, totalRTPPkts)
}
