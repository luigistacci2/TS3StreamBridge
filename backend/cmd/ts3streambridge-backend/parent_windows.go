//go:build windows

package main

import (
	"context"

	"golang.org/x/sys/windows"
)

// watchParentProcess monitors pid via Windows SYNCHRONIZE handle and invokes
// onExit immediately when the parent TS3 process terminates.
func watchParentProcess(ctx context.Context, pid int, onExit func()) {
	if pid <= 0 || onExit == nil {
		return
	}
	h, err := windows.OpenProcess(windows.SYNCHRONIZE, false, uint32(pid))
	if err != nil {
		// Parent already gone or inaccessible.
		onExit()
		return
	}

	go func() {
		defer windows.CloseHandle(h)
		done := make(chan struct{})
		go func() {
			_, _ = windows.WaitForSingleObject(h, windows.INFINITE)
			close(done)
		}()
		select {
		case <-done:
			onExit()
		case <-ctx.Done():
		}
	}()
}
