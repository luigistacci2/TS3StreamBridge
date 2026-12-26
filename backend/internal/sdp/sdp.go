package sdp

import (
	"regexp"
	"strings"
)

// MaxCommandLineBytes matches teamspeak-go/stream's safe command-line budget
// (TeamSpeak 6 server 6.0.0-beta13.1 drops lines >= 9,204 bytes silently).
const MaxCommandLineBytes = 9150

var audioSectionRe = regexp.MustCompile(`(?m)^m=audio[ \t]`)

// HasAudioSection reports whether the SDP contains an m=audio media section.
// Official TeamSpeak 6 clients refuse to answer SDP offers without m=audio.
func HasAudioSection(sdp string) bool {
	return audioSectionRe.MatchString(sdp)
}

// TrimCodecs filters payload types on m=video and m=audio sections to retain
// only the requested codecs (case-insensitive, e.g. "H264", "VP8", "VP9", "AV1",
// "OPUS") plus any matching rtx (apt=<pt>) payload types. Dropped payload types'
// a=rtpmap, a=fmtp, and a=rtcp-fb lines are removed, while all ICE, DTLS, SSRC,
// extmap, mid, direction, and wildcard rtcp-fb attributes are preserved intact.
//
// Passing an empty keep slice for a media kind leaves that media kind untouched.
// If none of the requested codecs match a media section, that section is left
// unmodified to avoid emitting an invalid m= line with zero payload types.
func TrimCodecs(sdp string, keepVideo []string, keepAudio []string) string {
	if sdp == "" || (len(keepVideo) == 0 && len(keepAudio) == 0) {
		return sdp
	}

	eol := "\n"
	if strings.Contains(sdp, "\r\n") {
		eol = "\r\n"
	}
	trailingEOL := strings.HasSuffix(sdp, "\n")

	normalized := strings.ReplaceAll(sdp, "\r\n", "\n")
	if trailingEOL {
		normalized = strings.TrimSuffix(normalized, "\n")
	}
	lines := strings.Split(normalized, "\n")

	// Split into session header and media sections.
	var sections [][]string
	cur := make([]string, 0, len(lines))
	for _, line := range lines {
		if strings.HasPrefix(line, "m=") {
			sections = append(sections, cur)
			cur = []string{line}
		} else {
			cur = append(cur, line)
		}
	}
	sections = append(sections, cur)

	videoSet := makeCodecSet(keepVideo)
	audioSet := makeCodecSet(keepAudio)

	out := make([]string, 0, len(lines))
	for i, sec := range sections {
		if i == 0 || len(sec) == 0 {
			out = append(out, sec...)
			continue
		}
		header := sec[0]
		switch {
		case strings.HasPrefix(header, "m=video ") && len(videoSet) > 0:
			out = append(out, trimMediaSection(sec, videoSet)...)
		case strings.HasPrefix(header, "m=audio ") && len(audioSet) > 0:
			out = append(out, trimMediaSection(sec, audioSet)...)
		default:
			out = append(out, sec...)
		}
	}

	result := strings.Join(out, eol)
	if trailingEOL {
		result += eol
	}
	return result
}

func makeCodecSet(names []string) map[string]struct{} {
	if len(names) == 0 {
		return nil
	}
	set := make(map[string]struct{}, len(names))
	for _, n := range names {
		n = strings.ToLower(strings.TrimSpace(n))
		if n != "" {
			set[n] = struct{}{}
		}
	}
	return set
}

func trimMediaSection(sec []string, keep map[string]struct{}) []string {
	mFields := strings.Fields(sec[0])
	if len(mFields) <= 3 {
		return sec
	}

	// First pass: map payload type -> codec name, and payload type -> apt target (for rtx).
	ptCodec := make(map[string]string)
	rtxApt := make(map[string]string)

	for _, line := range sec[1:] {
		if rest, ok := strings.CutPrefix(line, "a=rtpmap:"); ok {
			pt, codecSpec, ok := strings.Cut(rest, " ")
			if !ok {
				continue
			}
			codecName, _, _ := strings.Cut(codecSpec, "/")
			ptCodec[pt] = strings.ToLower(strings.TrimSpace(codecName))
		} else if rest, ok := strings.CutPrefix(line, "a=fmtp:"); ok {
			pt, params, ok := strings.Cut(rest, " ")
			if !ok {
				continue
			}
			if apt := extractApt(params); apt != "" {
				rtxApt[pt] = apt
			}
		}
	}

	// Identify primary kept payload types.
	kept := make(map[string]struct{})
	for _, pt := range mFields[3:] {
		if codec, ok := ptCodec[pt]; ok {
			if _, want := keep[codec]; want {
				kept[pt] = struct{}{}
			}
		}
	}

	// If nothing matched, keep the original section to avoid producing an invalid SDP.
	if len(kept) == 0 {
		return sec
	}

	// Second pass: keep RTX payload types whose apt references a kept primary PT.
	for _, pt := range mFields[3:] {
		if ptCodec[pt] == "rtx" {
			if apt, ok := rtxApt[pt]; ok {
				if _, want := kept[apt]; want {
					kept[pt] = struct{}{}
				}
			}
		}
	}

	// Rebuild m= line preserving original payload type order.
	newM := make([]string, 0, len(mFields))
	newM = append(newM, mFields[:3]...)
	for _, pt := range mFields[3:] {
		if _, ok := kept[pt]; ok {
			newM = append(newM, pt)
		}
	}

	out := make([]string, 0, len(sec))
	out = append(out, strings.Join(newM, " "))

	for _, line := range sec[1:] {
		if pt, ok := payloadTypeForAttr(line); ok {
			if pt != "*" {
				if _, keepPT := kept[pt]; !keepPT {
					continue
				}
			}
		}
		out = append(out, line)
	}

	return out
}

func extractApt(params string) string {
	for _, part := range strings.Split(params, ";") {
		part = strings.TrimSpace(part)
		if val, ok := strings.CutPrefix(part, "apt="); ok {
			return strings.TrimSpace(val)
		}
	}
	return ""
}

// payloadTypeForAttr extracts the payload type token from a=rtpmap:<pt>,
// a=fmtp:<pt>, or a=rtcp-fb:<pt>. Returns ("", false) for all other lines.
func payloadTypeForAttr(line string) (string, bool) {
	for _, prefix := range []string{"a=rtpmap:", "a=fmtp:", "a=rtcp-fb:"} {
		if rest, ok := strings.CutPrefix(line, prefix); ok {
			pt, _, found := strings.Cut(rest, " ")
			if found && pt != "" {
				return pt, true
			}
		}
	}
	return "", false
}

// EstimateEscapedSize computes the exact UTF-8 byte length of s after TeamSpeak
// wire escaping (matching teamspeak-go/internal/wire.Escape).
func EstimateEscapedSize(s string) int {
	n := len(s)
	for i := 0; i < len(s); i++ {
		switch s[i] {
		case '\\', '/', ' ', '|', '\a', '\b', '\f', '\n', '\r', '\t', '\v':
			n++
		}
	}
	return n
}

// FitsTS6Limit reports whether cmdPrefix + TeamSpeak-escaped sdp fits within the
// safe TS6 command-line limit (9,150 bytes).
func FitsTS6Limit(cmdPrefix, sdp string) bool {
	return len(cmdPrefix)+EstimateEscapedSize(sdp) <= MaxCommandLineBytes
}
