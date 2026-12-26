//go:build !windows

package ipc

import (
	"context"
	"errors"
	"io"
)

// DialPipe is only supported on Windows.
func DialPipe(_ context.Context, _ string) (io.ReadWriteCloser, error) {
	return nil, errors.New("ipc: Windows named pipes are not supported on this platform")
}
