package publisher

import (
	"strings"
	"testing"

	"github.com/pion/webrtc/v4"

	"ts3streambridge-backend/internal/sdp"
)

func TestPublisherOfferSDP_TS6Compatibility(t *testing.T) {
	codecs := []struct {
		name        string
		wantStrings []string
		rtxPTs      []string
		answerCap   webrtc.RTPCodecCapability
		answerPT    webrtc.PayloadType
	}{
		{
			name:        "vp9",
			wantStrings: []string{"a=rtpmap:98 VP9/90000", "a=fmtp:98 profile-id=0", "a=rtpmap:99 rtx/90000", "a=fmtp:99 apt=98", "opus/48000/2"},
			rtxPTs:      []string{"99"},
			answerCap: webrtc.RTPCodecCapability{
				MimeType:    webrtc.MimeTypeVP9,
				ClockRate:   90000,
				SDPFmtpLine: "profile-id=0",
			},
			answerPT: 98,
		},
		{
			name:        "vp8",
			wantStrings: []string{"a=rtpmap:96 VP8/90000", "a=rtpmap:97 rtx/90000", "a=fmtp:97 apt=96", "opus/48000/2"},
			rtxPTs:      []string{"97"},
			answerCap: webrtc.RTPCodecCapability{
				MimeType:  webrtc.MimeTypeVP8,
				ClockRate: 90000,
			},
			answerPT: 96,
		},
		{
			name:        "h264",
			wantStrings: []string{"profile-level-id=42e01f", "profile-level-id=42001f", "profile-level-id=4d001f", "rtx/90000", "opus/48000/2"},
			rtxPTs:      []string{"103", "105", "107", "113"},
			answerCap: webrtc.RTPCodecCapability{
				MimeType:    webrtc.MimeTypeH264,
				ClockRate:   90000,
				SDPFmtpLine: "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f",
			},
			answerPT: 106,
		},
	}

	for _, tc := range codecs {
		t.Run(tc.name, func(t *testing.T) {
			api, err := newPublisherWebRTCAPI(tc.name)
			if err != nil {
				t.Fatalf("newPublisherWebRTCAPI(%s): %v", tc.name, err)
			}
			videoTrack, audioTrack, err := createSharedTracks(tc.name)
			if err != nil {
				t.Fatalf("createSharedTracks(%s): %v", tc.name, err)
			}

			pc, err := api.NewPeerConnection(defaultWebRTCConfig(nil))
			if err != nil {
				t.Fatalf("NewPeerConnection: %v", err)
			}
			defer pc.Close()

			if _, err := pc.AddTransceiverFromTrack(videoTrack, webrtc.RTPTransceiverInit{
				Direction: webrtc.RTPTransceiverDirectionSendonly,
			}); err != nil {
				t.Fatalf("AddTransceiverFromTrack(video): %v", err)
			}
			if _, err := pc.AddTransceiverFromTrack(audioTrack, webrtc.RTPTransceiverInit{
				Direction: webrtc.RTPTransceiverDirectionSendonly,
			}); err != nil {
				t.Fatalf("AddTransceiverFromTrack(audio): %v", err)
			}

			offer, err := pc.CreateOffer(&webrtc.OfferOptions{
				OfferAnswerOptions: webrtc.OfferAnswerOptions{
					ICETricklingSupported: true,
				},
			})
			if err != nil {
				t.Fatalf("CreateOffer: %v", err)
			}
			if err := pc.SetLocalDescription(offer); err != nil {
				t.Fatalf("SetLocalDescription: %v", err)
			}

			raw := offer.SDP
			t.Logf("Publisher %s Offer (%d bytes)", tc.name, len(raw))

			if strings.Contains(strings.ToLower(raw), "a=cryptex") {
				t.Errorf("offer must not contain a=cryptex")
			}

			videoIdx := strings.Index(raw, "m=video ")
			audioIdx := strings.Index(raw, "m=audio ")
			if videoIdx < 0 || audioIdx < 0 || videoIdx > audioIdx {
				t.Fatalf("m=video (%d) must precede m=audio (%d)", videoIdx, audioIdx)
			}

			if strings.Contains(raw, "a=sendrecv") {
				t.Errorf("offer must not contain a=sendrecv")
			}
			if got := strings.Count(raw, "a=sendonly"); got != 2 {
				t.Errorf("expected 2 a=sendonly lines, got %d", got)
			}

			videoSec := raw[videoIdx:audioIdx]
			audioSec := raw[audioIdx:]
			if !strings.Contains(videoSec, sdesMidHeaderExtURI) || !strings.Contains(audioSec, sdesMidHeaderExtURI) {
				t.Errorf("both m=video and m=audio must include sdes:mid")
			}
			if !strings.Contains(raw, "a=ice-options:trickle") {
				t.Errorf("offer missing a=ice-options:trickle")
			}

			for _, want := range tc.wantStrings {
				if !strings.Contains(raw, want) {
					t.Errorf("offer missing %q", want)
				}
			}
			for _, rtxPT := range tc.rtxPTs {
				if strings.Contains(raw, "a=rtcp-fb:"+rtxPT+" ") {
					t.Errorf("offer must not attach invalid a=rtcp-fb to RTX payload type %s", rtxPT)
				}
			}
			if !sdp.FitsTS6Limit("respondjoinstreamrequest ", raw) {
				t.Errorf("offer (%d bytes) exceeds TS6 command-line budget", len(raw))
			}

			// Verify full offer/answer round-trip against a strict single-codec viewer.
			viewerME := &webrtc.MediaEngine{}
			if err := viewerME.RegisterCodec(webrtc.RTPCodecParameters{
				RTPCodecCapability: tc.answerCap,
				PayloadType:        tc.answerPT,
			}, webrtc.RTPCodecTypeVideo); err != nil {
				t.Fatalf("viewer register video: %v", err)
			}
			if err := viewerME.RegisterCodec(webrtc.RTPCodecParameters{
				RTPCodecCapability: webrtc.RTPCodecCapability{
					MimeType:    webrtc.MimeTypeOpus,
					ClockRate:   48000,
					Channels:    2,
					SDPFmtpLine: "minptime=10;useinbandfec=1",
				},
				PayloadType: 111,
			}, webrtc.RTPCodecTypeAudio); err != nil {
				t.Fatalf("viewer register Opus: %v", err)
			}
			viewerAPI := webrtc.NewAPI(webrtc.WithMediaEngine(viewerME))
			vpc, err := viewerAPI.NewPeerConnection(defaultWebRTCConfig(nil))
			if err != nil {
				t.Fatalf("viewer NewPeerConnection: %v", err)
			}
			defer vpc.Close()

			if err := vpc.SetRemoteDescription(offer); err != nil {
				t.Fatalf("viewer SetRemoteDescription: %v", err)
			}
			ans, err := vpc.CreateAnswer(nil)
			if err != nil {
				t.Fatalf("viewer CreateAnswer: %v", err)
			}
			if err := vpc.SetLocalDescription(ans); err != nil {
				t.Fatalf("viewer SetLocalDescription: %v", err)
			}
			if err := pc.SetRemoteDescription(ans); err != nil {
				t.Fatalf("publisher SetRemoteDescription: %v", err)
			}
		})
	}
}
