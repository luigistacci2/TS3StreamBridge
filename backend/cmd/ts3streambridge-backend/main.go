package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log/slog"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/honeybbq/teamspeak-go/stream"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/publisher"
	"ts3streambridge-backend/internal/session"
	"ts3streambridge-backend/internal/ui"
)

type publishAdapter struct {
	pub *publisher.Publisher
}

func (a publishAdapter) ListSources(ctx context.Context) (any, error) {
	return a.pub.ListSources(ctx)
}

func (a publishAdapter) StartPublish(ctx context.Context, raw json.RawMessage) error {
	var opts publisher.StartOptions
	if err := json.Unmarshal(raw, &opts); err != nil {
		return fmt.Errorf("invalid start_publish options: %w", err)
	}
	return a.pub.Start(ctx, opts)
}

func (a publishAdapter) StopPublish(ctx context.Context) error {
	return a.pub.Stop(ctx)
}

func (a publishAdapter) SetBitrate(kbps int) {
	a.pub.SetBitrate(kbps)
}

func (a publishAdapter) Status() any {
	return a.pub.Status()
}

func main() {
	var (
		standalone  = flag.Bool("standalone", false, "Run in standalone CLI test mode without TS3 plugin IPC")
		addr        = flag.String("addr", "", "TS6 server host:port (standalone mode)")
		nick        = flag.String("nick", "TS3StreamBridge", "Base nickname (standalone mode)")
		pass        = flag.String("pass", "", "Optional server password (standalone mode)")
		channel     = flag.String("channel", "", "Optional default channel ID or path (standalone mode)")
		channelPass = flag.String("channel-pass", "", "Optional channel password (standalone mode)")
		modeFlag    = flag.String("mode", "", "Optional connection mode override: always_sync or on_demand")
		configDirFl = flag.String("config-dir", "", "Optional config directory override")
		viewerExe   = flag.String("viewer-exe", "", "Optional path to ts3streambridge-viewer.exe")
		captureExe  = flag.String("capture-exe", "", "Optional path to ts3streambridge-capture.exe")
		openBrowser = flag.Bool("open-browser", false, "Open the viewer UI in the system browser (standalone mode)")
	)
	flag.Parse()

	pipePath := strings.TrimSpace(os.Getenv("TS3SB_PIPE"))
	isPluginMode := pipePath != "" && !*standalone

	configDir := strings.TrimSpace(*configDirFl)
	if configDir == "" {
		envCfg := strings.TrimSpace(os.Getenv("TS3SB_CONFIG_DIR"))
		if envCfg != "" && filepath.IsAbs(envCfg) {
			configDir = envCfg
		}
	}
	if configDir == "" {
		configDir = defaultConfigDir()
	}

	migratedFiles, migrateErr := config.MigrateLegacyConfigDir(configDir)

	pluginDir := strings.TrimSpace(os.Getenv("TS3SB_PLUGIN_DIR"))
	if pluginDir != "" && !filepath.IsAbs(pluginDir) {
		pluginDir = ""
	}
	if pluginDir == "" {
		if exe, err := os.Executable(); err == nil && filepath.IsAbs(exe) {
			pluginDir = filepath.Dir(exe)
		}
	}

	logger, closeLog := setupLogger(configDir, !isPluginMode)
	defer closeLog()

	logger.Info("ts3streambridge-backend starting",
		"plugin_mode", isPluginMode,
		"config_dir", configDir,
		"plugin_dir", pluginDir,
	)
	if migrateErr != nil {
		logger.Warn("legacy config migration warning", "err", migrateErr)
	} else if len(migratedFiles) > 0 {
		logger.Info("migrated legacy ts6stream files into ts3streambridge config dir", "files", migratedFiles)
	}

	cfg, err := config.Load(configDir)
	if err != nil {
		logger.Warn("failed to load config; using defaults", "err", err)
		cfg = config.Default()
	}
	if *modeFlag != "" {
		cfg.ConnectionMode = *modeFlag
		cfg = config.Normalize(cfg)
	}

	mgr := session.NewManager(configDir, cfg, logger.With("component", "session"))
	uiSrv, err := ui.NewServer(mgr, logger.With("component", "ui"))
	if err != nil {
		logger.Error("failed to create UI server", "err", err)
		os.Exit(1)
	}
	if err := uiSrv.Start(); err != nil {
		logger.Error("failed to start UI server", "err", err)
		os.Exit(1)
	}

	launcher := NewViewerLauncher(pluginDir, *viewerExe, uiSrv, logger.With("component", "launcher"))
	pub := publisher.New(pluginDir, *captureExe, mgr, logger.With("component", "publisher"))
	if excludePID := resolveExcludeAudioPID(); excludePID > 0 {
		pub.SetExcludeAudioPID(excludePID)
		logger.Info("configured TS3 process-tree audio exclusion for screen sharing", "exclude_audio_pid", excludePID)
	}
	pub.OnStatus(func(st publisher.PublishStatus) {
		uiSrv.BroadcastPublishStatus(st)
	})
	uiSrv.SetPublishHandler(publishAdapter{pub: pub})
	mgr.SetPublishHooks(session.PublishHooks{
		OnCompanionDisconnected: func() {
			sctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			_ = pub.Stop(sctx)
		},
		OnStopRequested: func(ctx context.Context) error {
			return pub.Stop(ctx)
		},
	})

	// Wire session manager -> UI server callbacks.
	mgr.OnStateChange(func(st ipc.StateUpdateMsg) {
		uiSrv.BroadcastState(st)
	})
	mgr.SetWatchCallbacks(session.WatchCallbacks{
		OnCandidate: func(streamID string, cand stream.IceCandidate) {
			uiSrv.SendWatchCandidate(streamID, cand)
		},
		OnClosed: func(streamID string, cause string, reason uint32) {
			uiSrv.SendWatchClosed(streamID, cause, reason)
		},
	})

	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()

	exitCode := 0
	defer func() {
		shutCtx, shutCancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer shutCancel()
		_ = pub.Stop(shutCtx)
		_ = mgr.Close(shutCtx)
		_ = uiSrv.Close(shutCtx)
		logger.Info("ts3streambridge-backend exited cleanly")
		if exitCode != 0 {
			closeLog()
			os.Exit(exitCode)
		}
	}()

	if isPluginMode {
		if err := runPluginMode(ctx, cancel, pipePath, mgr, pub, uiSrv, launcher, logger); err != nil {
			logger.Error("plugin mode exited with error", "err", err)
			exitCode = 1
		}
		return
	}

	if !*standalone && *addr == "" {
		fmt.Fprintln(os.Stderr, "TS3SB_PIPE is not set. Pass --standalone --addr <host:port> to run standalone.")
		exitCode = 2
		return
	}
	runStandaloneMode(ctx, mgr, uiSrv, launcher, standaloneOpts{
		addr:        *addr,
		nick:        *nick,
		pass:        *pass,
		channel:     *channel,
		channelPass: *channelPass,
		openBrowser: *openBrowser,
		viewerExe:   *viewerExe,
	}, logger)
}

func runPluginMode(
	ctx context.Context,
	cancel context.CancelFunc,
	pipePath string,
	mgr *session.Manager,
	pub *publisher.Publisher,
	uiSrv *ui.Server,
	launcher *ViewerLauncher,
	logger *slog.Logger,
) error {
	token := os.Getenv("TS3SB_TOKEN")
	if parentPIDStr := strings.TrimSpace(os.Getenv("TS3SB_PARENT_PID")); parentPIDStr != "" {
		if pid, err := strconv.Atoi(parentPIDStr); err == nil && pid > 0 {
			watchParentProcess(ctx, pid, func() {
				logger.Info("TS3 parent process exited; shutting down backend", "parent_pid", pid)
				cancel()
			})
		}
	}

	dialCtx, dialCancel := context.WithTimeout(ctx, 6*time.Second)
	rwc, err := ipc.DialPipe(dialCtx, pipePath)
	dialCancel()
	if err != nil {
		return fmt.Errorf("failed to dial plugin named pipe %s: %w", pipePath, err)
	}

	ipcClient, err := ipc.NewClient(rwc, ipc.AuthMsg{
		Type:    ipc.TypeAuth,
		Token:   token,
		UIURL:   uiSrv.URL(),
		UIToken: uiSrv.Token(),
	}, logger.With("component", "ipc"))
	if err != nil {
		_ = rwc.Close()
		return fmt.Errorf("IPC auth handshake failed: %w", err)
	}
	defer ipcClient.Close()

	mgr.OnStateChange(func(st ipc.StateUpdateMsg) {
		if err := ipcClient.Send(st); err != nil {
			logger.Debug("ipc send state_update failed", "err", err)
		}
	})
	mgr.OnNotify(func(n ipc.NotifyUserMsg) {
		if err := ipcClient.Send(n); err != nil {
			logger.Debug("ipc send notify_user failed", "err", err)
		}
		uiSrv.BroadcastToast(n.Level, n.Message)
	})

	// Send initial state immediately after auth.
	_ = ipcClient.Send(mgr.State())

	handlers := ipc.Handlers{
		OnServerConnected: func(m ipc.ServerConnectedMsg) {
			mgr.OnServerConnected(m)
		},
		OnServerDisconnected: func(m ipc.ServerDisconnectedMsg) {
			mgr.OnServerDisconnected(m.HandlerID)
		},
		OnChannelChanged: func(m ipc.ChannelChangedMsg) {
			mgr.OnChannelChanged(m)
		},
		OnClientsSnapshot: func(m ipc.ClientsSnapshotMsg) {
			mgr.OnClientsSnapshot(m)
		},
		OnPeerStream: func(m ipc.PeerStreamMsg) {
			mgr.OnPeerStream(m)
		},
		OnUIAction: func(m ipc.UIActionMsg) {
			go handleUIAction(ctx, m, mgr, pub, ipcClient, uiSrv, launcher, logger)
		},
		OnShutdown: func(ipc.ShutdownMsg) {
			logger.Info("received shutdown IPC command from plugin")
			cancel()
		},
		OnUnknown: func(msgType string, _ json.RawMessage) {
			logger.Debug("ignoring unknown IPC message type", "type", msgType)
		},
	}

	if err := ipcClient.ReadLoop(ctx, func(msg ipc.Message) {
		if err := ipc.Dispatch(msg, handlers); err != nil {
			logger.Warn("IPC dispatch error", "type", msg.Type, "err", err)
		}
	}); err != nil && ctx.Err() == nil {
		logger.Info("IPC read loop ended", "err", err)
	}
	return nil
}

func handleUIAction(
	ctx context.Context,
	m ipc.UIActionMsg,
	mgr *session.Manager,
	pub *publisher.Publisher,
	ipcClient *ipc.Client,
	uiSrv *ui.Server,
	launcher *ViewerLauncher,
	logger *slog.Logger,
) {
	logger.Info("handling ui_action",
		"action", m.Action,
		"handler_id", m.HandlerID,
		"target_clid", m.TargetCLID,
		"target_nick", m.TargetNick,
	)

	switch m.Action {
	case ipc.ActionOpenPanel:
		if err := launcher.OpenOrCommand("open_panel", "panel", ""); err != nil {
			logger.Warn("failed to open panel", "err", err)
		}

	case ipc.ActionOpenSettings:
		if err := launcher.OpenOrCommand("settings", "settings", ""); err != nil {
			logger.Warn("failed to open settings", "err", err)
		}

	case ipc.ActionStartStream:
		if err := launcher.OpenOrCommand("start_stream", "start", ""); err != nil {
			logger.Warn("failed to open start_stream", "err", err)
		}

	case ipc.ActionStopStream:
		go func() {
			sctx, cancel := context.WithTimeout(ctx, 8*time.Second)
			defer cancel()
			if err := pub.Stop(sctx); err != nil {
				uiSrv.BroadcastToast("error", fmt.Sprintf("Failed to stop stream: %v", err))
				return
			}
			uiSrv.BroadcastToast("info", "Stopped stream")
		}()

	case ipc.ActionRefreshStreams:
		go func() {
			rctx, cancel := context.WithTimeout(ctx, 20*time.Second)
			defer cancel()
			if err := mgr.RefreshStreams(rctx); err != nil {
				msg := err.Error()
				_ = ipcClient.Send(ipc.NotifyUserMsg{
					Type:      ipc.TypeNotifyUser,
					HandlerID: m.HandlerID,
					Level:     "warn",
					Message:   msg,
				})
				uiSrv.BroadcastToast("warn", msg)
				return
			}
			uiSrv.BroadcastToast("info", "Stream list refreshed")
		}()

	case ipc.ActionSetLocalNotifications:
		enabled := m.Value == "1" || strings.EqualFold(m.Value, "on") || strings.EqualFold(m.Value, "true")
		if err := mgr.SetLocalStreamNotifications(enabled); err != nil {
			_ = ipcClient.Send(ipc.NotifyUserMsg{
				Type:      ipc.TypeNotifyUser,
				HandlerID: m.HandlerID,
				Level:     "error",
				Message:   fmt.Sprintf("Unable to save notification settings: %v", err),
			})
			return
		}
		stateStr := "disabled"
		if enabled {
			stateStr = "enabled"
		}
		_ = ipcClient.Send(ipc.NotifyUserMsg{
			Type:      ipc.TypeNotifyUser,
			HandlerID: m.HandlerID,
			Level:     "info",
			Message:   "Local stream notifications " + stateStr + ".",
		})

	case ipc.ActionWatchClient:
		go func() {
			// Fast-path: if the target user's stream is already known (e.g. via zero-slot
			// TS3<->TS3 sendPluginCommand discovery or active companion), launch viewer directly;
			// StartWatch will connect Companion on-demand and wait for stream info if needed.
			if st, ok := mgr.ResolveStreamForClient(m.TargetCLID, m.TargetUID, m.TargetNick); ok {
				if err := launcher.OpenOrCommand("watch", "watch", st.ID); err != nil {
					logger.Warn("failed to launch viewer for stream", "stream_id", st.ID, "err", err)
				}
				return
			}

			// Otherwise connect Companion on-demand to discover official TS6 streams.
			rctx, cancel := context.WithTimeout(ctx, 20*time.Second)
			defer cancel()
			didRefresh := false
			if !mgr.State().CompanionConnected {
				if err := mgr.RefreshStreams(rctx); err != nil {
					msg := err.Error()
					_ = ipcClient.Send(ipc.NotifyUserMsg{
						Type:      ipc.TypeNotifyUser,
						HandlerID: m.HandlerID,
						Level:     "error",
						Message:   msg,
					})
					uiSrv.BroadcastToast("error", msg)
					return
				}
				didRefresh = true
			}

			// Poll briefly after initial connect so async stream announcements can arrive.
			deadline := time.Now().Add(2 * time.Second)
			for {
				if st, ok := mgr.ResolveStreamForClient(m.TargetCLID, m.TargetUID, m.TargetNick); ok {
					if err := launcher.OpenOrCommand("watch", "watch", st.ID); err != nil {
						logger.Warn("failed to launch viewer for stream", "stream_id", st.ID, "err", err)
					}
					return
				}
				if !didRefresh || time.Now().After(deadline) {
					break
				}
				select {
				case <-time.After(100 * time.Millisecond):
				case <-rctx.Done():
					return
				}
			}

			targetName := m.TargetNick
			if targetName == "" {
				targetName = fmt.Sprintf("client #%d", m.TargetCLID)
			}
			msg := fmt.Sprintf("No active TS6 stream found for %s", targetName)
			_ = ipcClient.Send(ipc.NotifyUserMsg{
				Type:      ipc.TypeNotifyUser,
				HandlerID: m.HandlerID,
				Level:     "info",
				Message:   msg,
			})
			uiSrv.BroadcastToast("info", msg)
			_ = launcher.OpenOrCommand("open_panel", "panel", "")
		}()
	}
}

type standaloneOpts struct {
	addr        string
	nick        string
	pass        string
	channel     string
	channelPass string
	openBrowser bool
	viewerExe   string
}

func runStandaloneMode(
	ctx context.Context,
	mgr *session.Manager,
	uiSrv *ui.Server,
	launcher *ViewerLauncher,
	opts standaloneOpts,
	logger *slog.Logger,
) {
	mgr.OnNotify(func(n ipc.NotifyUserMsg) {
		logger.Info("notification", "level", n.Level, "message", n.Message)
		uiSrv.BroadcastToast(n.Level, n.Message)
	})

	pageURL := uiSrv.PageURL("panel", "")
	fmt.Printf("TS3StreamBridge standalone UI: %s\n", pageURL)

	if opts.addr != "" {
		host, port := splitHostPortDefault(opts.addr, 9987)
		var chID uint64
		var chPath string
		if parsed, err := strconv.ParseUint(opts.channel, 10, 64); err == nil && parsed > 0 {
			chID = parsed
		} else {
			chPath = opts.channel
		}

		mgr.OnServerConnected(ipc.ServerConnectedMsg{
			Type:                 ipc.TypeServerConnected,
			HandlerID:            1,
			Host:                 host,
			Port:                 port,
			ServerPassword:       opts.pass,
			ServerName:           opts.addr,
			CapabilityExtensions: "STREAM_P2P",
			StreamP2P:            true,
			SelfNick:             opts.nick,
			ChannelID:            chID,
			ChannelPath:          chPath,
			ChannelPassword:      opts.channelPass,
		})
	}

	if opts.viewerExe != "" {
		if err := launcher.LaunchViewer("panel", ""); err != nil {
			logger.Warn("failed to launch viewer exe", "err", err)
		}
	} else if opts.openBrowser {
		if err := OpenSystemBrowser(pageURL); err != nil {
			logger.Warn("failed to open browser", "err", err)
		}
	}

	<-ctx.Done()
}

func splitHostPortDefault(raw string, defaultPort uint16) (string, uint16) {
	raw = strings.TrimSpace(raw)
	if host, portStr, err := net.SplitHostPort(raw); err == nil {
		if p, err := strconv.ParseUint(portStr, 10, 16); err == nil && p > 0 {
			return host, uint16(p)
		}
		return host, defaultPort
	}
	return raw, defaultPort
}

func resolveExcludeAudioPID() uint32 {
	if raw, ok := os.LookupEnv("TS3SB_EXCLUDE_AUDIO_PID"); ok {
		raw = strings.TrimSpace(raw)
		if pid, err := strconv.ParseUint(raw, 10, 32); err == nil {
			// Explicit "0" intentionally disables PID exclusion for diagnostics.
			return uint32(pid)
		}
	}
	if raw := strings.TrimSpace(os.Getenv("TS3SB_PARENT_PID")); raw != "" {
		if pid, err := strconv.ParseUint(raw, 10, 32); err == nil && pid > 0 {
			return uint32(pid)
		}
	}
	// In standalone mode (no TS3 parent), exclude our own process tree (including child viewer/WebView2).
	if pid := os.Getpid(); pid > 0 {
		return uint32(pid)
	}
	return 0
}

func defaultConfigDir() string {
	base, err := os.UserConfigDir()
	if err != nil || base == "" {
		return "."
	}
	return filepath.Join(base, "TS3Client", "ts3streambridge")
}

func setupLogger(configDir string, alsoStderr bool) (*slog.Logger, func()) {
	var writers []io.Writer
	var logFile *os.File

	if configDir != "" {
		if err := os.MkdirAll(configDir, 0o700); err == nil {
			f, err := os.OpenFile(filepath.Join(configDir, "backend.log"), os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o600)
			if err == nil {
				logFile = f
				writers = append(writers, f)
			}
		}
	}
	if alsoStderr || len(writers) == 0 {
		writers = append(writers, os.Stderr)
	}

	var w io.Writer
	if len(writers) == 1 {
		w = writers[0]
	} else {
		w = io.MultiWriter(writers...)
	}

	handler := slog.NewTextHandler(w, &slog.HandlerOptions{Level: slog.LevelInfo})
	closeFn := func() {
		if logFile != nil {
			_ = logFile.Close()
		}
	}
	return slog.New(handler), closeFn
}
