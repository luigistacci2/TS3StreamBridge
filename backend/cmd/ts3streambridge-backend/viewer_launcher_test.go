package main

import (
	"os"
	"path/filepath"
	"testing"
)

func TestResolveViewerPathIndependentOfCWD(t *testing.T) {
	root := t.TempDir()
	binDir := filepath.Join(root, "plugins", "ts3streambridge_win64")
	if err := os.MkdirAll(binDir, 0o755); err != nil {
		t.Fatalf("mkdir: %v", err)
	}
	backendExe := filepath.Join(binDir, "ts3streambridge-backend.exe")
	viewerExe := filepath.Join(binDir, viewerBinaryName)
	if err := os.WriteFile(backendExe, []byte("exe"), 0o644); err != nil {
		t.Fatalf("write backend: %v", err)
	}
	if err := os.WriteFile(viewerExe, []byte("exe"), 0o644); err != nil {
		t.Fatalf("write viewer: %v", err)
	}

	// Switch to a completely unrelated CWD containing a decoy relative viewer file.
	otherCWD := t.TempDir()
	if err := os.WriteFile(filepath.Join(otherCWD, viewerBinaryName), []byte("decoy"), 0o644); err != nil {
		t.Fatalf("write decoy: %v", err)
	}
	origCWD, err := os.Getwd()
	if err != nil {
		t.Fatalf("getwd: %v", err)
	}
	if err := os.Chdir(otherCWD); err != nil {
		t.Fatalf("chdir: %v", err)
	}
	t.Cleanup(func() { _ = os.Chdir(origCWD) })

	// 1. Resolves next to backendExe even with empty or relative pluginDir.
	for _, pluginDir := range []string{"", ".", "relative\\dir"} {
		got := resolveViewerPathFrom("", pluginDir, backendExe)
		if got != viewerExe {
			t.Fatalf("pluginDir=%q: got %q, want %q", pluginDir, got, viewerExe)
		}
		if !filepath.IsAbs(got) {
			t.Fatalf("expected absolute path, got %q", got)
		}
	}

	// 2. Resolves under <plugins>/ts3streambridge_win64/ when pluginDir is the parent plugins folder.
	got := resolveViewerPathFrom("", filepath.Join(root, "plugins"), filepath.Join(root, "other", "ts3streambridge-backend.exe"))
	if got != viewerExe {
		t.Fatalf("parent plugins dir: got %q, want %q", got, viewerExe)
	}

	// 3. Resolves dev sibling build layout (../viewer/ts3streambridge-viewer.exe).
	devBackend := filepath.Join(root, "build", "backend", "ts3streambridge-backend.exe")
	devViewer := filepath.Join(root, "build", "viewer", viewerBinaryName)
	if err := os.MkdirAll(filepath.Dir(devBackend), 0o755); err != nil {
		t.Fatalf("mkdir devBackend: %v", err)
	}
	if err := os.MkdirAll(filepath.Dir(devViewer), 0o755); err != nil {
		t.Fatalf("mkdir devViewer: %v", err)
	}
	if err := os.WriteFile(devViewer, []byte("dev"), 0o644); err != nil {
		t.Fatalf("write devViewer: %v", err)
	}
	got = resolveViewerPathFrom("", "", devBackend)
	if got != devViewer {
		t.Fatalf("dev sibling layout: got %q, want %q", got, devViewer)
	}
}
