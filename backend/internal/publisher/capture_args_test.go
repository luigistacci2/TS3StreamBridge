package publisher

import (
	"encoding/json"
	"slices"
	"testing"
)

func TestBuildCaptureArgs_ExcludePID(t *testing.T) {
	opts := StartOptions{
		Width:       1920,
		Height:      1080,
		FPS:         60,
		BitrateKbps: 6000,
		HWEncode:    true,
		AudioMode:   "system",
	}

	argsWithExclude := buildCaptureArgs("monitor", "monitor:0", "vp9", opts, true, 4242)
	idx := slices.Index(argsWithExclude, "--exclude-pid")
	if idx < 0 || idx+1 >= len(argsWithExclude) || argsWithExclude[idx+1] != "4242" {
		t.Fatalf("expected --exclude-pid 4242 in args, got: %v", argsWithExclude)
	}
	if slices.Contains(argsWithExclude, "--audio-pid") {
		t.Fatalf("did not expect --audio-pid when AudioPID==0, got: %v", argsWithExclude)
	}

	argsWithoutExclude := buildCaptureArgs("monitor", "monitor:0", "vp9", opts, false, 0)
	if slices.Contains(argsWithoutExclude, "--exclude-pid") {
		t.Fatalf("did not expect --exclude-pid when excludeAudioPID==0, got: %v", argsWithoutExclude)
	}

	noneOpts := opts
	noneOpts.AudioMode = "none"
	noneOpts.AudioPID = 9001
	argsNone := buildCaptureArgs("monitor", "monitor:0", "vp9", noneOpts, true, 4242)
	if slices.Contains(argsNone, "--exclude-pid") || slices.Contains(argsNone, "--audio-pid") {
		t.Fatalf("did not expect audio PID flags when audio_mode=none, got: %v", argsNone)
	}

	appOpts := opts
	appOpts.AudioMode = "app"
	appOpts.AudioPID = 9001
	argsApp := buildCaptureArgs("window", "window:1234", "vp9", appOpts, true, 4242)
	idxAudio := slices.Index(argsApp, "--audio-pid")
	idxExcl := slices.Index(argsApp, "--exclude-pid")
	if idxAudio < 0 || argsApp[idxAudio+1] != "9001" {
		t.Fatalf("expected --audio-pid 9001 in app args, got: %v", argsApp)
	}
	if idxExcl < 0 || argsApp[idxExcl+1] != "4242" {
		t.Fatalf("expected --exclude-pid 4242 alongside --audio-pid for self-tree suppression, got: %v", argsApp)
	}
}

func TestStartOptions_ExcludeAudioPIDNotUnmarshalableFromJSON(t *testing.T) {
	var opts StartOptions
	raw := []byte(`{"audio_mode":"system","exclude_audio_pid":99999}`)
	if err := json.Unmarshal(raw, &opts); err != nil {
		t.Fatalf("unmarshal failed: %v", err)
	}
	if opts.ExcludeAudioPID != 0 {
		t.Fatalf("ExcludeAudioPID must ignore external JSON, got %d", opts.ExcludeAudioPID)
	}
}

func TestPublisherSetExcludeAudioPID(t *testing.T) {
	p := New("", "", nil, nil)
	p.SetExcludeAudioPID(1337)
	p.mu.Lock()
	got := p.excludeAudioPID
	p.mu.Unlock()
	if got != 1337 {
		t.Fatalf("expected excludeAudioPID=1337, got %d", got)
	}
}
