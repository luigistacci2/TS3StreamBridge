//go:build windows

package ipc

import (
	"context"
	"errors"
	"fmt"
	"io"
	"sync"
	"sync/atomic"
	"time"

	"golang.org/x/sys/windows"
)

const (
	pipeDialTimeout = 5 * time.Second
	pipeRetryDelay  = 25 * time.Millisecond
)

// overlappedPipe wraps a full-duplex FILE_FLAG_OVERLAPPED Windows Named Pipe handle
// so concurrent Read and Write calls never deadlock each other and Close() waits for
// all in-flight I/O before closing the underlying OS handle (preventing handle-reuse races).
type overlappedPipe struct {
	handle   windows.Handle
	readMu   sync.Mutex
	writeMu  sync.Mutex
	stateMu  sync.Mutex
	inflight sync.WaitGroup
	closed   atomic.Bool
}

func (p *overlappedPipe) beginOp() (windows.Handle, bool) {
	p.stateMu.Lock()
	defer p.stateMu.Unlock()
	if p.closed.Load() || p.handle == windows.InvalidHandle {
		return windows.InvalidHandle, false
	}
	p.inflight.Add(1)
	return p.handle, true
}

func (p *overlappedPipe) Read(buf []byte) (int, error) {
	if len(buf) == 0 {
		return 0, nil
	}
	p.readMu.Lock()
	defer p.readMu.Unlock()

	h, ok := p.beginOp()
	if !ok {
		return 0, io.EOF
	}
	defer p.inflight.Done()

	ev, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return 0, err
	}
	defer windows.CloseHandle(ev)

	ov := windows.Overlapped{HEvent: ev}
	var n uint32
	err = windows.ReadFile(h, buf, &n, &ov)
	if err != nil {
		if errors.Is(err, windows.ERROR_IO_PENDING) {
			err = windows.GetOverlappedResult(h, &ov, &n, true)
		}
		if err != nil {
			if errors.Is(err, windows.ERROR_BROKEN_PIPE) ||
				errors.Is(err, windows.ERROR_PIPE_NOT_CONNECTED) ||
				errors.Is(err, windows.ERROR_OPERATION_ABORTED) {
				return int(n), io.EOF
			}
			return int(n), err
		}
	}
	if n == 0 {
		return 0, io.EOF
	}
	return int(n), nil
}

func (p *overlappedPipe) Write(buf []byte) (int, error) {
	if len(buf) == 0 {
		return 0, nil
	}
	p.writeMu.Lock()
	defer p.writeMu.Unlock()

	h, ok := p.beginOp()
	if !ok {
		return 0, errors.New("ipc: pipe closed")
	}
	defer p.inflight.Done()

	ev, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return 0, err
	}
	defer windows.CloseHandle(ev)

	total := 0
	for total < len(buf) {
		_ = windows.ResetEvent(ev)
		ov := windows.Overlapped{HEvent: ev}
		var n uint32
		err = windows.WriteFile(h, buf[total:], &n, &ov)
		if err != nil {
			if errors.Is(err, windows.ERROR_IO_PENDING) {
				err = windows.GetOverlappedResult(h, &ov, &n, true)
			}
			if err != nil {
				return total + int(n), err
			}
		}
		if n == 0 {
			return total, io.ErrShortWrite
		}
		total += int(n)
	}
	return total, nil
}

func (p *overlappedPipe) Close() error {
	p.stateMu.Lock()
	if !p.closed.CompareAndSwap(false, true) {
		p.stateMu.Unlock()
		return nil
	}
	h := p.handle
	p.stateMu.Unlock()

	if h != windows.InvalidHandle {
		_ = windows.CancelIoEx(h, nil)
	}
	// Wait for all in-flight Read/Write syscalls to return before closing the handle.
	p.inflight.Wait()

	p.stateMu.Lock()
	p.handle = windows.InvalidHandle
	p.stateMu.Unlock()
	if h != windows.InvalidHandle {
		return windows.CloseHandle(h)
	}
	return nil
}

// DialPipe connects to a Windows Named Pipe (e.g. \\.\pipe\ts3streambridge-ipc-<pid>-<hex>)
// in full-duplex overlapped mode, retrying up to 5 seconds on ERROR_PIPE_BUSY or ERROR_FILE_NOT_FOUND.
func DialPipe(ctx context.Context, pipePath string) (io.ReadWriteCloser, error) {
	if pipePath == "" {
		return nil, errors.New("ipc: pipePath is empty")
	}
	pathPtr, err := windows.UTF16PtrFromString(pipePath)
	if err != nil {
		return nil, fmt.Errorf("ipc: invalid pipe path: %w", err)
	}

	deadline := time.Now().Add(pipeDialTimeout)
	for {
		handle, err := windows.CreateFile(
			pathPtr,
			windows.GENERIC_READ|windows.GENERIC_WRITE,
			0,
			nil,
			windows.OPEN_EXISTING,
			windows.FILE_FLAG_OVERLAPPED,
			0,
		)
		if err == nil {
			return &overlappedPipe{handle: handle}, nil
		}

		retryable := errors.Is(err, windows.ERROR_PIPE_BUSY) || errors.Is(err, windows.ERROR_FILE_NOT_FOUND)
		if !retryable || time.Now().After(deadline) {
			return nil, fmt.Errorf("ipc: open pipe %s: %w", pipePath, err)
		}

		select {
		case <-ctx.Done():
			return nil, fmt.Errorf("ipc: open pipe %s: %w", pipePath, ctx.Err())
		case <-time.After(pipeRetryDelay):
		}
	}
}
