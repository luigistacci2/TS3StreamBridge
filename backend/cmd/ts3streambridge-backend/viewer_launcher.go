package main

import (
	"errors"
	"fmt"
	"log/slog"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"

	"ts3streambridge-backend/internal/ui"
)

const viewerBinaryName = "ts3streambridge-viewer.exe"

// ViewerLauncher opens ts3streambridge-viewer.exe when no UI WebSocket client is connected,
// or pushes a live "command" message to an already open viewer window.
type ViewerLauncher struct {
	pluginDir      string
	explicitViewer string
	uiSrv          *ui.Server
	logger         *slog.Logger
}

// NewViewerLauncher creates a ViewerLauncher tied to uiSrv.
func NewViewerLauncher(pluginDir, explicitViewer string, uiSrv *ui.Server, logger *slog.Logger) *ViewerLauncher {
	if logger == nil {
		logger = slog.New(slog.DiscardHandler)
	}
	return &ViewerLauncher{
		pluginDir:      pluginDir,
		explicitViewer: explicitViewer,
		uiSrv:          uiSrv,
		logger:         logger,
	}
}

// OpenOrCommand routes a UI action to an already connected viewer via WebSocket,
// or launches ts3streambridge-viewer.exe with the authenticated page URL if no viewer is open.
func (l *ViewerLauncher) OpenOrCommand(action, mode, streamID string) error {
	if l.uiSrv.HasClients() {
		l.uiSrv.BroadcastCommand(action, streamID)
		return nil
	}
	return l.LaunchViewer(mode, streamID)
}

// LaunchViewer starts ts3streambridge-viewer.exe pointing at the authenticated UI URL,
// falling back to the system browser if the viewer binary is not present.
func (l *ViewerLauncher) LaunchViewer(mode, streamID string) error {
	targetURL := l.uiSrv.PageURL(mode, streamID)
	viewerPath := l.resolveViewerPath()
	if viewerPath != "" {
		cmd := exec.Command(viewerPath, targetURL)
		cmd.Dir = filepath.Dir(viewerPath)
		if err := cmd.Start(); err != nil {
			return fmt.Errorf("launch viewer %s: %w", viewerPath, err)
		}
		l.logger.Info("launched ts3streambridge-viewer", "path", viewerPath, "mode", mode, "stream_id", streamID)
		go func() {
			if err := cmd.Wait(); err != nil {
				l.logger.Debug("viewer process exited", "err", err)
			}
		}()
		return nil
	}

	l.logger.Warn("ts3streambridge-viewer.exe not found; falling back to system browser", "plugin_dir", l.pluginDir)
	return OpenSystemBrowser(targetURL)
}

func (l *ViewerLauncher) resolveViewerPath() string {
	exe, _ := os.Executable()
	return resolveViewerPathFrom(l.explicitViewer, l.pluginDir, exe)
}

func resolveViewerPathFrom(explicitViewer, pluginDir, backendExe string) string {
	candidates := make([]string, 0, 6)
	add := func(p string) {
		if p == "" {
			return
		}
		p = filepath.Clean(p)
		for _, existing := range candidates {
			if existing == p {
				return
			}
		}
		candidates = append(candidates, p)
	}

	if explicitViewer != "" {
		if abs, err := filepath.Abs(explicitViewer); err == nil {
			add(abs)
		} else {
			add(explicitViewer)
		}
	}
	if backendExe != "" && filepath.IsAbs(backendExe) {
		exeDir := filepath.Dir(backendExe)
		add(filepath.Join(exeDir, viewerBinaryName))
		add(filepath.Join(exeDir, "..", "viewer", viewerBinaryName))
	}
	if pluginDir != "" && filepath.IsAbs(pluginDir) {
		add(filepath.Join(pluginDir, viewerBinaryName))
		add(filepath.Join(pluginDir, "ts3streambridge_win64", viewerBinaryName))
		add(filepath.Join(pluginDir, "ts3streambridge", viewerBinaryName))
	}

	for _, c := range candidates {
		if info, err := os.Stat(c); err == nil && !info.IsDir() {
			return c
		}
	}
	return ""
}

// OpenSystemBrowser opens targetURL using the OS default browser.
func OpenSystemBrowser(targetURL string) error {
	if targetURL == "" {
		return errors.New("empty URL")
	}
	var cmd *exec.Cmd
	switch runtime.GOOS {
	case "windows":
		cmd = exec.Command("rundll32", "url.dll,FileProtocolHandler", targetURL)
	case "darwin":
		cmd = exec.Command("open", targetURL)
	default:
		cmd = exec.Command("xdg-open", targetURL)
	}
	if err := cmd.Start(); err != nil {
		return fmt.Errorf("open browser: %w", err)
	}
	go func() { _ = cmd.Wait() }()
	return nil
}
