package session

import (
	"context"
	"errors"
	"io"
	"net"
	"strings"

	teamspeak "github.com/honeybbq/teamspeak-go"
	"github.com/honeybbq/teamspeak-go/errcode"
	"github.com/honeybbq/teamspeak-go/stream"
)

// ErrorKind categorizes Companion connection failures so callers and UI can react
// accurately without infinite retries or ambiguous error text.
type ErrorKind string

const (
	ErrKindNone        ErrorKind = ""
	ErrKindServerFull  ErrorKind = "server_full"
	ErrKindChannelFull ErrorKind = "channel_full"
	ErrKindAuth        ErrorKind = "auth"
	ErrKindPermissions ErrorKind = "permissions"
	ErrKindDuplicate   ErrorKind = "duplicate"
	ErrKindTimeout     ErrorKind = "timeout"
	ErrKindUnsupported ErrorKind = "unsupported"
	ErrKindUnknown     ErrorKind = "unknown"

	// ServerFullMessage is shown whenever the TS6 server has reached its maximum client slot limit.
	ServerFullMessage = "Unable to start stream: the server is full. TS3StreamBridge requires a temporary companion slot."
)

// CompanionError wraps a companion connection failure with a structured category,
// a clear user-facing message, and a strict retryability decision.
type CompanionError struct {
	Kind        ErrorKind
	UserMessage string
	Retryable   bool
	Cause       error
}

func (e *CompanionError) Error() string {
	if e == nil {
		return ""
	}
	if e.UserMessage != "" {
		return e.UserMessage
	}
	if e.Cause != nil {
		return e.Cause.Error()
	}
	return string(e.Kind)
}

func (e *CompanionError) Unwrap() error {
	if e == nil {
		return nil
	}
	return e.Cause
}

// ClassifyConnectError maps TeamSpeak server errors, network/context timeouts,
// and protocol capability errors into explicit non-ambiguous categories.
func ClassifyConnectError(err error) *CompanionError {
	if err == nil {
		return nil
	}
	var existing *CompanionError
	if errors.As(err, &existing) {
		return existing
	}

	if errors.Is(err, ErrNotTS6Server) {
		return &CompanionError{
			Kind:        ErrKindUnsupported,
			UserMessage: "This server does not support TeamSpeak 6 streaming (STREAM_P2P unavailable).",
			Retryable:   false,
			Cause:       err,
		}
	}
	var unsup *stream.UnsupportedError
	if errors.As(err, &unsup) {
		return &CompanionError{
			Kind:        ErrKindUnsupported,
			UserMessage: "This server does not support TeamSpeak 6 streaming (STREAM_P2P unavailable).",
			Retryable:   false,
			Cause:       err,
		}
	}

	// Explicit TeamSpeak server error codes first.
	if errors.Is(err, errcode.ServerMaxClientsReached) ||
		errors.Is(err, errcode.ClientProtocolLimitReached) ||
		errors.Is(err, errcode.ProvisioningNoSlotsAvailable) {
		return &CompanionError{
			Kind:        ErrKindServerFull,
			UserMessage: ServerFullMessage,
			Retryable:   false,
			Cause:       err,
		}
	}

	if errors.Is(err, errcode.ChannelMaxClientsReached) {
		return &CompanionError{
			Kind:        ErrKindChannelFull,
			UserMessage: "The current channel is full: unable to move the Companion into this channel.",
			Retryable:   false,
			Cause:       err,
		}
	}

	if errors.Is(err, errcode.ServerInvalidPassword) ||
		errors.Is(err, errcode.ChannelInvalidPassword) ||
		errors.Is(err, errcode.ClientInvalidPassword) {
		return &CompanionError{
			Kind:        ErrKindAuth,
			UserMessage: "Authentication failed: invalid server or channel password.",
			Retryable:   false,
			Cause:       err,
		}
	}

	if errors.Is(err, errcode.BanFlooding) {
		return &CompanionError{
			Kind:        ErrKindPermissions,
			UserMessage: "Connection temporarily rate-limited by the server (anti-flood). Wait a few seconds and try again.",
			Retryable:   false,
			Cause:       err,
		}
	}

	if errors.Is(err, errcode.PermissionsClientInsufficient) ||
		errors.Is(err, errcode.PermissionDefaultGroupForbidden) ||
		errors.Is(err, errcode.ConnectFailedBanned) {
		low := strings.ToLower(err.Error())
		if strings.Contains(low, "flood") {
			return &CompanionError{
				Kind:        ErrKindPermissions,
				UserMessage: "Connection temporarily rate-limited by the server (anti-flood). Wait a few seconds and try again.",
				Retryable:   false,
				Cause:       err,
			}
		}
		return &CompanionError{
			Kind:        ErrKindPermissions,
			UserMessage: "Insufficient permissions or access denied on the TeamSpeak server.",
			Retryable:   false,
			Cause:       err,
		}
	}

	if errors.Is(err, errcode.ClientTooManyClonesConnected) ||
		errors.Is(err, errcode.ClientNicknameInUse) {
		return &CompanionError{
			Kind:        ErrKindDuplicate,
			UserMessage: "Duplicate connection detected on the server (clone limit or nickname already in use). Wait a few seconds and try again.",
			Retryable:   errors.Is(err, errcode.ClientTooManyClonesConnected),
			Cause:       err,
		}
	}

	// Fallback text matching for wrapped or unknown TeamSpeak server errors.
	var tsErr *teamspeak.ServerError
	if errors.As(err, &tsErr) {
		low := strings.ToLower(tsErr.Message + " " + tsErr.ExtraMessage)
		switch {
		case strings.Contains(low, "server maxclient") ||
			strings.Contains(low, "maxclients") ||
			strings.Contains(low, "server is full") ||
			strings.Contains(low, "no(more) slots") ||
			strings.Contains(low, "slot limit"):
			return &CompanionError{
				Kind:        ErrKindServerFull,
				UserMessage: ServerFullMessage,
				Retryable:   false,
				Cause:       err,
			}
		case strings.Contains(low, "channel maxclient"):
			return &CompanionError{
				Kind:        ErrKindChannelFull,
				UserMessage: "The current channel is full: unable to move the Companion into this channel.",
				Retryable:   false,
				Cause:       err,
			}
		case strings.Contains(low, "invalid server password") ||
			strings.Contains(low, "invalid channel password") ||
			strings.Contains(low, "invalid loginname or password") ||
			strings.Contains(low, "invalid password"):
			return &CompanionError{
				Kind:        ErrKindAuth,
				UserMessage: "Authentication failed: invalid server or channel password.",
				Retryable:   false,
				Cause:       err,
			}
		case strings.Contains(low, "insufficient client permissions") ||
			strings.Contains(low, "banned") ||
			strings.Contains(low, "forbidden"):
			return &CompanionError{
				Kind:        ErrKindPermissions,
				UserMessage: "Insufficient permissions or access denied on the TeamSpeak server.",
				Retryable:   false,
				Cause:       err,
			}
		case strings.Contains(low, "too many clones") || strings.Contains(low, "nickname is already in use"):
			return &CompanionError{
				Kind:        ErrKindDuplicate,
				UserMessage: "Duplicate connection detected on the server (clone limit or nickname already in use). Wait a few seconds and try again.",
				Retryable:   strings.Contains(low, "too many clones"),
				Cause:       err,
			}
		}
	}

	// Network / timeout detection.
	if errors.Is(err, context.DeadlineExceeded) {
		return &CompanionError{
			Kind:        ErrKindTimeout,
			UserMessage: "Connection to the TeamSpeak 6 server timed out. Verify that the server is online and reachable.",
			Retryable:   false,
			Cause:       err,
		}
	}
	var netErr net.Error
	if errors.As(err, &netErr) && netErr.Timeout() {
		return &CompanionError{
			Kind:        ErrKindTimeout,
			UserMessage: "Connection to the TeamSpeak 6 server timed out. Verify that the server is online and reachable.",
			Retryable:   false,
			Cause:       err,
		}
	}
	lowErr := strings.ToLower(err.Error())
	switch {
	case strings.Contains(lowErr, "server maxclient") ||
		strings.Contains(lowErr, "maxclients reached") ||
		strings.Contains(lowErr, "code 1027"):
		return &CompanionError{
			Kind:        ErrKindServerFull,
			UserMessage: ServerFullMessage,
			Retryable:   false,
			Cause:       err,
		}
	case strings.Contains(lowErr, "too many clones") || strings.Contains(lowErr, "code 521"):
		return &CompanionError{
			Kind:        ErrKindDuplicate,
			UserMessage: "Duplicate connection detected on the server (clone limit or nickname already in use). Wait a few seconds and try again.",
			Retryable:   true,
			Cause:       err,
		}
	case strings.Contains(lowErr, "invalid server password") || strings.Contains(lowErr, "invalid password"):
		return &CompanionError{
			Kind:        ErrKindAuth,
			UserMessage: "Authentication failed: invalid server or channel password.",
			Retryable:   false,
			Cause:       err,
		}
	case strings.Contains(lowErr, "insufficient client permissions") || strings.Contains(lowErr, "banned"):
		return &CompanionError{
			Kind:        ErrKindPermissions,
			UserMessage: "Insufficient permissions or access denied on the TeamSpeak server.",
			Retryable:   false,
			Cause:       err,
		}
	case strings.Contains(lowErr, "timeout") ||
		strings.Contains(lowErr, "connection refused") ||
		strings.Contains(lowErr, "no such host") ||
		errors.Is(err, io.EOF):
		return &CompanionError{
			Kind:        ErrKindTimeout,
			UserMessage: "Connection timeout or network error while connecting to the TeamSpeak 6 server.",
			Retryable:   false,
			Cause:       err,
		}
	}

	return &CompanionError{
		Kind:        ErrKindUnknown,
		UserMessage: "Unable to connect the TS3StreamBridge Companion: " + err.Error(),
		Retryable:   false,
		Cause:       err,
	}
}
