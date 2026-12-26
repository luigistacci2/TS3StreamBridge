package publisher

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
)

const (
	FrameMagic       = "T3SB"
	FrameHeaderSize  = 20
	MaxFramePayload  = 16 * 1024 * 1024
	KindVideoH264    = uint8(1)
	KindAudioOpus    = uint8(2)
	KindTelemetry    = uint8(3)
	KindVideoVP9     = uint8(4)
	KindVideoVP8     = uint8(5)
	FlagKeyframe     = uint8(0x01)
	FlagHwEncoded    = uint8(0x02)
)

// Frame is one binary T3SB packet produced by ts3streambridge-capture.exe.
type Frame struct {
	Kind        uint8
	Flags       uint8
	TimestampUs uint64
	Payload     []byte
}

// IsKeyframe reports whether the keyframe flag bit is set.
func (f Frame) IsKeyframe() bool { return f.Flags&FlagKeyframe != 0 }

// IsHwEncoded reports whether the hardware-encoded flag bit is set.
func (f Frame) IsHwEncoded() bool { return f.Flags&FlagHwEncoded != 0 }

// ReadFrame reads the next binary T3SB frame from r.
func ReadFrame(r io.Reader) (Frame, error) {
	var hdr [FrameHeaderSize]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return Frame{}, err
	}
	if string(hdr[0:4]) != FrameMagic {
		return Frame{}, fmt.Errorf("publisher: invalid T3SB magic %q", hdr[0:4])
	}
	kind := hdr[4]
	flags := hdr[5]
	tsUs := binary.LittleEndian.Uint64(hdr[8:16])
	length := binary.LittleEndian.Uint32(hdr[16:20])
	if length > MaxFramePayload {
		return Frame{}, fmt.Errorf("publisher: frame payload too large (%d bytes)", length)
	}
	payload := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(r, payload); err != nil {
			return Frame{}, err
		}
	}
	return Frame{
		Kind:        kind,
		Flags:       flags,
		TimestampUs: tsUs,
		Payload:     payload,
	}, nil
}

// WriteFrame writes a T3SB frame to w (used by tests and tools).
func WriteFrame(w io.Writer, f Frame) error {
	if len(f.Payload) > MaxFramePayload {
		return errors.New("publisher: payload exceeds MaxFramePayload")
	}
	var hdr [FrameHeaderSize]byte
	copy(hdr[0:4], FrameMagic)
	hdr[4] = f.Kind
	hdr[5] = f.Flags
	binary.LittleEndian.PutUint64(hdr[8:16], f.TimestampUs)
	binary.LittleEndian.PutUint32(hdr[16:20], uint32(len(f.Payload)))
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	if len(f.Payload) > 0 {
		if _, err := w.Write(f.Payload); err != nil {
			return err
		}
	}
	return nil
}
