package sdp

import (
	"strings"
	"testing"
)

const realisticChromiumSDP = "v=0\r\n" +
	"o=- 4611731400430051336 2 IN IP4 127.0.0.1\r\n" +
	"s=-\r\n" +
	"t=0 0\r\n" +
	"a=group:BUNDLE 0 1\r\n" +
	"a=extmap-allow-mixed\r\n" +
	"a=msid-semantic: WMS stream1\r\n" +
	"m=audio 9 UDP/TLS/RTP/SAVPF 111 63 9 0 8 13 110 126\r\n" +
	"c=IN IP4 0.0.0.0\r\n" +
	"a=rtcp:9 IN IP4 0.0.0.0\r\n" +
	"a=ice-ufrag:ufragA\r\n" +
	"a=ice-pwd:passwordAudio123456789012\r\n" +
	"a=ice-options:trickle\r\n" +
	"a=fingerprint:sha-256 AA:BB:CC:DD\r\n" +
	"a=setup:actpass\r\n" +
	"a=mid:0\r\n" +
	"a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level\r\n" +
	"a=sendonly\r\n" +
	"a=rtcp-mux\r\n" +
	"a=rtpmap:111 opus/48000/2\r\n" +
	"a=rtcp-fb:111 transport-cc\r\n" +
	"a=fmtp:111 minptime=10;useinbandfec=1\r\n" +
	"a=rtpmap:63 red/48000/2\r\n" +
	"a=fmtp:63 111/111\r\n" +
	"a=rtpmap:9 G722/8000\r\n" +
	"a=rtpmap:0 PCMU/8000\r\n" +
	"a=rtpmap:8 PCMA/8000\r\n" +
	"a=rtpmap:13 CN/8000\r\n" +
	"a=rtpmap:110 telephone-event/48000\r\n" +
	"a=rtpmap:126 telephone-event/8000\r\n" +
	"a=ssrc:1001 cname:audio-cname\r\n" +
	"m=video 9 UDP/TLS/RTP/SAVPF 96 97 98 99 100 101 102 103 45 46\r\n" +
	"c=IN IP4 0.0.0.0\r\n" +
	"a=rtcp:9 IN IP4 0.0.0.0\r\n" +
	"a=ice-ufrag:ufragV\r\n" +
	"a=ice-pwd:passwordVideo123456789012\r\n" +
	"a=ice-options:trickle\r\n" +
	"a=fingerprint:sha-256 AA:BB:CC:DD\r\n" +
	"a=setup:actpass\r\n" +
	"a=mid:1\r\n" +
	"a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\r\n" +
	"a=sendonly\r\n" +
	"a=rtcp-mux\r\n" +
	"a=rtcp-rsize\r\n" +
	"a=rtcp-fb:* nack\r\n" +
	"a=rtpmap:96 VP8/90000\r\n" +
	"a=rtcp-fb:96 goog-remb\r\n" +
	"a=rtcp-fb:96 ccm fir\r\n" +
	"a=rtcp-fb:96 nack\r\n" +
	"a=rtcp-fb:96 nack pli\r\n" +
	"a=rtpmap:97 rtx/90000\r\n" +
	"a=fmtp:97 apt=96\r\n" +
	"a=rtpmap:98 VP9/90000\r\n" +
	"a=rtcp-fb:98 nack pli\r\n" +
	"a=fmtp:98 profile-id=0\r\n" +
	"a=rtpmap:99 rtx/90000\r\n" +
	"a=fmtp:99 apt=98\r\n" +
	"a=rtpmap:100 H264/90000\r\n" +
	"a=rtcp-fb:100 nack pli\r\n" +
	"a=fmtp:100 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n" +
	"a=rtpmap:101 rtx/90000\r\n" +
	"a=fmtp:101 apt=100;rtx-time=3000\r\n" +
	"a=rtpmap:102 red/90000\r\n" +
	"a=rtpmap:103 ulpfec/90000\r\n" +
	"a=rtpmap:45 AV1/90000\r\n" +
	"a=rtpmap:46 rtx/90000\r\n" +
	"a=fmtp:46 apt=45\r\n" +
	"a=ssrc-group:FID 2001 2002\r\n" +
	"a=ssrc:2001 cname:video-cname\r\n" +
	"a=ssrc:2002 cname:video-cname\r\n"

func TestHasAudioSection(t *testing.T) {
	if !HasAudioSection(realisticChromiumSDP) {
		t.Error("expected HasAudioSection=true for Chromium SDP")
	}

	videoOnly := "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=rtpmap:96 VP8/90000\r\n"
	if HasAudioSection(videoOnly) {
		t.Error("expected HasAudioSection=false for video-only SDP")
	}

	tabAudio := "v=0\nm=audio\t9 UDP/TLS/RTP/SAVPF 111\n"
	if !HasAudioSection(tabAudio) {
		t.Error("expected HasAudioSection=true for tab-delimited m=audio")
	}
}

func TestTrimCodecsChromiumSDP(t *testing.T) {
	trimmed := TrimCodecs(realisticChromiumSDP, []string{"H264", "VP8"}, []string{"OPUS"})

	// Check CRLF preservation.
	if !strings.Contains(trimmed, "\r\n") || !strings.HasSuffix(trimmed, "\r\n") {
		t.Error("expected CRLF line endings preserved")
	}

	// Audio m= line should only have 111 (Opus).
	if !strings.Contains(trimmed, "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n") {
		t.Errorf("unexpected audio m-line in:\n%s", trimmed)
	}
	// Video m= line should have 96, 97 (VP8 + rtx), 100, 101 (H264 + rtx).
	if !strings.Contains(trimmed, "m=video 9 UDP/TLS/RTP/SAVPF 96 97 100 101\r\n") {
		t.Errorf("unexpected video m-line in:\n%s", trimmed)
	}

	// Dropped codecs must be absent.
	for _, unwanted := range []string{
		"G722", "PCMU", "PCMA", "telephone-event", "a=rtpmap:63",
		"VP9", "a=rtpmap:99", "AV1", "a=rtpmap:46", "ulpfec", "a=rtpmap:102",
	} {
		if strings.Contains(trimmed, unwanted) {
			t.Errorf("trimmed SDP still contains unwanted %q", unwanted)
		}
	}

	// Kept codecs, matching RTX, ICE, DTLS, SSRC, extmap, mid, direction, and wildcard rtcp-fb must be preserved.
	for _, want := range []string{
		"a=ice-ufrag:ufragA",
		"a=ice-pwd:passwordAudio123456789012",
		"a=ice-ufrag:ufragV",
		"a=fingerprint:sha-256 AA:BB:CC:DD",
		"a=setup:actpass",
		"a=mid:0",
		"a=mid:1",
		"a=sendonly",
		"a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level",
		"a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time",
		"a=rtcp-fb:* nack",
		"a=rtpmap:111 opus/48000/2",
		"a=fmtp:111 minptime=10;useinbandfec=1",
		"a=rtpmap:96 VP8/90000",
		"a=fmtp:97 apt=96",
		"a=rtpmap:100 H264/90000",
		"a=fmtp:101 apt=100;rtx-time=3000",
		"a=ssrc-group:FID 2001 2002",
		"a=ssrc:1001 cname:audio-cname",
	} {
		if !strings.Contains(trimmed, want) {
			t.Errorf("trimmed SDP missing %q", want)
		}
	}

	if len(trimmed) >= len(realisticChromiumSDP) {
		t.Errorf("expected trimmed SDP (%d) to be smaller than original (%d)", len(trimmed), len(realisticChromiumSDP))
	}
}

func TestTrimCodecsNoMatchLeavesSectionIntact(t *testing.T) {
	pionSDP := "v=0\nm=video 9 UDP/TLS/RTP/SAVPF 96\na=rtpmap:96 VP8/90000\na=mid:0\n"
	got := TrimCodecs(pionSDP, []string{"AV1"}, nil)
	if got != pionSDP {
		t.Errorf("expected unmatched codec filter to preserve section:\ngot:\n%s\nwant:\n%s", got, pionSDP)
	}
}

func TestEstimateEscapedSizeAndTS6Limit(t *testing.T) {
	sample := "a b/c\\d|e\r\n\t"
	// Raw length is 12; escaped chars: ' ', '/', '\\', '|', '\r', '\n', '\t' (7 chars) -> 12 + 7 = 19.
	if got := EstimateEscapedSize(sample); got != 19 {
		t.Fatalf("EstimateEscapedSize(%q) = %d, want 19", sample, got)
	}

	prefix := "respondjoinstreamrequest id=12345678-1234-1234-1234-1234567890ab clid=42 msg= decision=1 offer="
	trimmed := TrimCodecs(realisticChromiumSDP, []string{"H264", "VP8"}, []string{"OPUS"})
	if !FitsTS6Limit(prefix, trimmed) {
		t.Errorf("expected trimmed Chromium SDP to fit TS6 limit (size=%d)", len(prefix)+EstimateEscapedSize(trimmed))
	}

	// Exact boundary checks at 9150 vs 9151 bytes.
	exactPrefix := "offer="
	payload9144 := strings.Repeat("a", MaxCommandLineBytes-len(exactPrefix))
	if !FitsTS6Limit(exactPrefix, payload9144) {
		t.Error("expected exact 9150-byte payload to fit")
	}
	if FitsTS6Limit(exactPrefix, payload9144+"a") {
		t.Error("expected 9151-byte payload to exceed TS6 limit")
	}
	// A space adds +1 escape byte, pushing 9144 bytes over to 9151.
	payloadWithSpace := strings.Repeat("a", MaxCommandLineBytes-len(exactPrefix)-1) + " "
	if FitsTS6Limit(exactPrefix, payloadWithSpace) {
		t.Error("expected 9150 raw bytes with 1 space (9151 escaped) to exceed TS6 limit")
	}
}
