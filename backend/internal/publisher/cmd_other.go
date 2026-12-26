//go:build !windows

package publisher

import "os/exec"

func hideCommandWindow(_ *exec.Cmd) {}
