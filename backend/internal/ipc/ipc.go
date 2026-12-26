package ipc

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"sync"
)

// Client speaks newline-delimited JSON over an authenticated IPC stream (e.g. a
// Windows Named Pipe or net.Pipe in tests).
type Client struct {
	rwc    io.ReadWriteCloser
	logger *slog.Logger

	writeMu   sync.Mutex
	closeOnce sync.Once
	closed    bool
}

// NewClient wraps rwc, immediately sends the required auth handshake message,
// and returns a thread-safe IPC Client.
func NewClient(rwc io.ReadWriteCloser, auth AuthMsg, logger *slog.Logger) (*Client, error) {
	if rwc == nil {
		return nil, errors.New("ipc: nil transport")
	}
	if logger == nil {
		logger = slog.New(slog.DiscardHandler)
	}
	if auth.Type == "" {
		auth.Type = TypeAuth
	}

	c := &Client{
		rwc:    rwc,
		logger: logger,
	}
	if err := c.Send(auth); err != nil {
		_ = c.Close()
		return nil, fmt.Errorf("ipc: send auth: %w", err)
	}
	return c, nil
}

// Send marshals msg as a single-line UTF-8 JSON object terminated by '\n'.
// It is safe for concurrent use by multiple goroutines.
func (c *Client) Send(msg any) error {
	payload, err := json.Marshal(msg)
	if err != nil {
		return fmt.Errorf("ipc: marshal message: %w", err)
	}
	if len(payload)+1 > MaxLineBytes {
		return fmt.Errorf("ipc: outgoing message exceeds max line size (%d > %d)", len(payload)+1, MaxLineBytes)
	}
	payload = append(payload, '\n')

	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	if c.closed {
		return io.ErrClosedPipe
	}
	_, err = c.rwc.Write(payload)
	if err != nil {
		return fmt.Errorf("ipc: write message: %w", err)
	}
	return nil
}

// ReadLoop reads NDJSON frames from the plugin until EOF, close, or context cancellation,
// invoking onMessage for each valid JSON frame.
func (c *Client) ReadLoop(ctx context.Context, onMessage func(Message)) error {
	// Close the underlying stream if ctx is cancelled so Scanner unblocks cleanly.
	stopWatch := make(chan struct{})
	defer close(stopWatch)
	go func() {
		select {
		case <-ctx.Done():
			_ = c.Close()
		case <-stopWatch:
		}
	}()

	scanner := bufio.NewScanner(c.rwc)
	scanner.Buffer(make([]byte, 64*1024), MaxLineBytes)

	for scanner.Scan() {
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}

		raw := make(json.RawMessage, len(line))
		copy(raw, line)

		var env Envelope
		if err := json.Unmarshal(raw, &env); err != nil {
			c.logger.Warn("ipc: ignoring malformed JSON line", "err", err)
			continue
		}
		if env.Type == "" {
			c.logger.Warn("ipc: ignoring message without type")
			continue
		}

		if onMessage != nil {
			onMessage(Message{Type: env.Type, Raw: raw})
		}
	}

	if err := scanner.Err(); err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		c.writeMu.Lock()
		wasClosed := c.closed
		c.writeMu.Unlock()
		if wasClosed {
			return nil
		}
		return fmt.Errorf("ipc: read loop: %w", err)
	}
	return nil
}

// Dispatch decodes msg according to its "type" field and invokes the matching callback in h.
func Dispatch(msg Message, h Handlers) error {
	switch msg.Type {
	case TypeServerConnected:
		var m ServerConnectedMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnServerConnected != nil {
			h.OnServerConnected(m)
		}
	case TypeServerDisconnected:
		var m ServerDisconnectedMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnServerDisconnected != nil {
			h.OnServerDisconnected(m)
		}
	case TypeChannelChanged:
		var m ChannelChangedMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnChannelChanged != nil {
			h.OnChannelChanged(m)
		}
	case TypeClientsSnapshot:
		var m ClientsSnapshotMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnClientsSnapshot != nil {
			h.OnClientsSnapshot(m)
		}
	case TypePeerStream:
		var m PeerStreamMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnPeerStream != nil {
			h.OnPeerStream(m)
		}
	case TypeUIAction:
		var m UIActionMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnUIAction != nil {
			h.OnUIAction(m)
		}
	case TypeShutdown:
		var m ShutdownMsg
		if err := json.Unmarshal(msg.Raw, &m); err != nil {
			return fmt.Errorf("ipc: decode %s: %w", msg.Type, err)
		}
		if h.OnShutdown != nil {
			h.OnShutdown(m)
		}
	default:
		if h.OnUnknown != nil {
			h.OnUnknown(msg.Type, msg.Raw)
		}
	}
	return nil
}

// Close closes the underlying IPC transport. It is safe to call multiple times.
func (c *Client) Close() error {
	var err error
	c.closeOnce.Do(func() {
		c.writeMu.Lock()
		c.closed = true
		c.writeMu.Unlock()
		err = c.rwc.Close()
	})
	return err
}
