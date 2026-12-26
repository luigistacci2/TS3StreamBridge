//go:build !windows

package main

import "context"

func watchParentProcess(_ context.Context, _ int, _ func()) {}
