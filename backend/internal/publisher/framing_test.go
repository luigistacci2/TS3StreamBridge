package publisher

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func TestFrameRoundTrip(t *testing.T) {
	var buf bytes.Buffer
	want := Frame{
		Kind:        KindVideoH264,
		Flags:       FlagKeyframe | FlagHwEncoded,
		TimestampUs: 123456789,
		Payload:     []byte{0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xE0, 0x1F},
	}
	if err := WriteFrame(&buf, want); err != nil {
		t.Fatalf("WriteFrame: %v", err)
	}
	got, err := ReadFrame(&buf)
	if err != nil {
		t.Fatalf("ReadFrame: %v", err)
	}
	if got.Kind != want.Kind || got.Flags != want.Flags || got.TimestampUs != want.TimestampUs {
		t.Fatalf("header mismatch: got %+v want %+v", got, want)
	}
	if !got.IsKeyframe() || !got.IsHwEncoded() {
		t.Fatalf("expected keyframe and hw_encoded flags")
	}
	if !bytes.Equal(got.Payload, want.Payload) {
		t.Fatalf("payload mismatch: got %x want %x", got.Payload, want.Payload)
	}
}

func TestNewPublisherMediaEngineAndSDP(t *testing.T) {
	api, err := newPublisherWebRTCAPI("vp9")
	if err != nil {
		t.Fatalf("newPublisherWebRTCAPI: %v", err)
	}
	pc, err := api.NewPeerConnection(defaultWebRTCConfig(nil))
	if err != nil {
		t.Fatalf("NewPeerConnection: %v", err)
	}
	defer pc.Close()

	vt, at, err := createSharedTracks("vp9")
	if err != nil {
		t.Fatalf("createSharedTracks: %v", err)
	}
	if _, err := pc.AddTrack(at); err != nil {
		t.Fatalf("AddTrack(audio): %v", err)
	}
	if _, err := pc.AddTrack(vt); err != nil {
		t.Fatalf("AddTrack(video): %v", err)
	}
	offer, err := pc.CreateOffer(nil)
	if err != nil {
		t.Fatalf("CreateOffer: %v", err)
	}
	if len(offer.SDP) > 5000 {
		t.Fatalf("trimmed publisher offer too large: %d bytes", len(offer.SDP))
	}
	t.Logf("Publisher trimmed SDP offer: %d bytes", len(offer.SDP))
}

func TestResolveCaptureExeIndependentOfCWD(t *testing.T) {
	root := t.TempDir()
	binDir := filepath.Join(root, "plugins", "ts3streambridge_win64")
	if err := os.MkdirAll(binDir, 0o755); err != nil {
		t.Fatalf("mkdir: %v", err)
	}
	backendExe := filepath.Join(binDir, "ts3streambridge-backend.exe")
	captureExe := filepath.Join(binDir, captureBinaryName)
	if err := os.WriteFile(backendExe, []byte("exe"), 0o644); err != nil {
		t.Fatalf("write backend: %v", err)
	}
	if err := os.WriteFile(captureExe, []byte("exe"), 0o644); err != nil {
		t.Fatalf("write capture: %v", err)
	}

	// Switch to an unrelated CWD containing a decoy relative capture binary.
	otherCWD := t.TempDir()
	if err := os.WriteFile(filepath.Join(otherCWD, captureBinaryName), []byte("decoy"), 0o644); err != nil {
		t.Fatalf("write decoy: %v", err)
	}
	origCWD, err := os.Getwd()
	if err != nil {
		t.Fatalf("getwd: %v", err)
	}
	if err := os.Chdir(otherCWD); err != nil {
		t.Fatalf("chdir: %v", err)
	}
	t.Cleanup(func() { _ = os.Chdir(origCWD) })

	// 1. Resolves side-by-side next to backendExe even with empty or relative pluginDir.
	for _, pluginDir := range []string{"", ".", "relative\\dir"} {
		got := resolveCaptureExeFrom("", pluginDir, backendExe)
		if got != captureExe {
			t.Fatalf("pluginDir=%q: got %q, want %q", pluginDir, got, captureExe)
		}
		if !filepath.IsAbs(got) {
			t.Fatalf("expected absolute path, got %q", got)
		}
	}

	// 2. Resolves under <plugins>/ts3streambridge_win64/ when pluginDir is the parent plugins folder.
	got := resolveCaptureExeFrom("", filepath.Join(root, "plugins"), filepath.Join(root, "other", "ts3streambridge-backend.exe"))
	if got != captureExe {
		t.Fatalf("parent plugins dir: got %q, want %q", got, captureExe)
	}

	// 3. Resolves dev sibling build layout (../capture/ts3streambridge-capture.exe).
	devBackend := filepath.Join(root, "build", "backend", "ts3streambridge-backend.exe")
	devCapture := filepath.Join(root, "build", "capture", captureBinaryName)
	if err := os.MkdirAll(filepath.Dir(devBackend), 0o755); err != nil {
		t.Fatalf("mkdir devBackend: %v", err)
	}
	if err := os.MkdirAll(filepath.Dir(devCapture), 0o755); err != nil {
		t.Fatalf("mkdir devCapture: %v", err)
	}
	if err := os.WriteFile(devCapture, []byte("dev"), 0o644); err != nil {
		t.Fatalf("write devCapture: %v", err)
	}
	got = resolveCaptureExeFrom("", "", devBackend)
	if got != devCapture {
		t.Fatalf("dev sibling layout: got %q, want %q", got, devCapture)
	}
}
