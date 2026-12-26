package config

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"

	"github.com/honeybbq/teamspeak-go/identity"
)

const (
	// ModeAlwaysSync connects the companion automatically whenever TS3 connects
	// to a TS6 server advertising STREAM_P2P.
	ModeAlwaysSync = "always_sync"
	// ModeOnDemand keeps 0 extra slots idle and connects the companion only when
	// watching, refreshing, or publishing streams (default).
	ModeOnDemand = "on_demand"

	// CurrentConfigVersion tracks schema defaults (v2 switched default mode to on_demand).
	CurrentConfigVersion = 2

	configFileName   = "config.json"
	identityFileName = "identity.key"
)

// TurnServer represents a user-configured TURN relay entry.
type TurnServer struct {
	URLs       []string `json:"urls"`
	Username   string   `json:"username,omitempty"`
	Credential string   `json:"credential,omitempty"`
}

// ICEServerJSON matches RTCIceServer JSON used by browsers/WebView2 and Pion.
type ICEServerJSON struct {
	URLs       []string `json:"urls"`
	Username   string   `json:"username,omitempty"`
	Credential string   `json:"credential,omitempty"`
}

// Config is persisted as JSON at <configDir>/config.json.
type Config struct {
	ConfigVersion            int          `json:"config_version,omitempty"`
	ConnectionMode           string       `json:"connection_mode"`
	AutoFollowChannel        bool         `json:"auto_follow_channel"`
	AutoAcceptViewers        bool         `json:"auto_accept_viewers"`
	BorderlessCapture        bool         `json:"borderless_capture"`
	LocalStreamNotifications bool         `json:"local_stream_notifications"`
	StunServers              []string     `json:"stun_servers"`
	TurnServers              []TurnServer `json:"turn_servers"`
	NicknameSuffix           string       `json:"nickname_suffix"`
}

// Default returns the default configuration for TS3StreamBridge.
func Default() Config {
	return Config{
		ConfigVersion:            CurrentConfigVersion,
		ConnectionMode:           ModeOnDemand,
		AutoFollowChannel:        true,
		AutoAcceptViewers:        true,
		BorderlessCapture:        true,
		LocalStreamNotifications: true,
		StunServers: []string{
			"stun:stun.l.google.com:19302",
			"stun:stun1.l.google.com:19302",
		},
		TurnServers:    []TurnServer{},
		NicknameSuffix: " [Stream]",
	}
}

// Normalize sanitizes invalid or nil fields in cfg while preserving explicit choices.
func Normalize(cfg Config) Config {
	if cfg.ConfigVersion < CurrentConfigVersion {
		cfg.ConfigVersion = CurrentConfigVersion
	}
	switch cfg.ConnectionMode {
	case ModeAlwaysSync, ModeOnDemand:
	default:
		cfg.ConnectionMode = ModeOnDemand
	}

	if cfg.StunServers == nil {
		cfg.StunServers = Default().StunServers
	} else {
		cleaned := make([]string, 0, len(cfg.StunServers))
		for _, u := range cfg.StunServers {
			u = strings.TrimSpace(u)
			if u != "" {
				cleaned = append(cleaned, u)
			}
		}
		cfg.StunServers = cleaned
	}

	if cfg.TurnServers == nil {
		cfg.TurnServers = []TurnServer{}
	} else {
		cleanedTurns := make([]TurnServer, 0, len(cfg.TurnServers))
		for _, t := range cfg.TurnServers {
			urls := make([]string, 0, len(t.URLs))
			for _, u := range t.URLs {
				u = strings.TrimSpace(u)
				if u != "" {
					urls = append(urls, u)
				}
			}
			if len(urls) == 0 {
				continue
			}
			cleanedTurns = append(cleanedTurns, TurnServer{
				URLs:       urls,
				Username:   strings.TrimSpace(t.Username),
				Credential: t.Credential,
			})
		}
		cfg.TurnServers = cleanedTurns
	}

	return cfg
}

// ICEServers converts configured STUN and TURN servers into RTCIceServer JSON entries.
func (c Config) ICEServers() []ICEServerJSON {
	out := make([]ICEServerJSON, 0, 1+len(c.TurnServers))

	stunURLs := make([]string, 0, len(c.StunServers))
	for _, u := range c.StunServers {
		u = strings.TrimSpace(u)
		if u != "" {
			stunURLs = append(stunURLs, u)
		}
	}
	if len(stunURLs) > 0 {
		out = append(out, ICEServerJSON{URLs: stunURLs})
	}

	for _, t := range c.TurnServers {
		urls := make([]string, 0, len(t.URLs))
		for _, u := range t.URLs {
			u = strings.TrimSpace(u)
			if u != "" {
				urls = append(urls, u)
			}
		}
		if len(urls) == 0 {
			continue
		}
		out = append(out, ICEServerJSON{
			URLs:       urls,
			Username:   t.Username,
			Credential: t.Credential,
		})
	}

	return out
}

// MigrateLegacyConfigDir copies legacy TS6Stream config/identity files (config.json,
// identity.key) from a sibling "ts6stream" directory into configDir if they do not
// already exist in configDir. Existing files are never overwritten and legacy files
// are left untouched as a backup.
func MigrateLegacyConfigDir(configDir string) ([]string, error) {
	if strings.TrimSpace(configDir) == "" {
		return nil, nil
	}
	cleanDir := filepath.Clean(configDir)
	if !strings.EqualFold(filepath.Base(cleanDir), "ts3streambridge") {
		return nil, nil
	}
	legacyDir := filepath.Join(filepath.Dir(cleanDir), "ts6stream")
	st, err := os.Stat(legacyDir)
	if err != nil || !st.IsDir() {
		return nil, nil
	}

	var migrated []string
	for _, name := range []string{configFileName, identityFileName} {
		dst := filepath.Join(cleanDir, name)
		if _, err := os.Stat(dst); err == nil {
			continue
		}
		src := filepath.Join(legacyDir, name)
		data, err := os.ReadFile(src)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				continue
			}
			return migrated, fmt.Errorf("config: read legacy %s: %w", name, err)
		}
		if err := writeFileAtomic(dst, data, 0o600); err != nil {
			return migrated, fmt.Errorf("config: migrate legacy %s: %w", name, err)
		}
		migrated = append(migrated, name)
	}
	return migrated, nil
}

// Load reads <configDir>/config.json, returning Default() if the file does not exist.
func Load(configDir string) (Config, error) {
	cfg := Default()
	if strings.TrimSpace(configDir) == "" {
		return cfg, nil
	}

	path := filepath.Join(configDir, configFileName)
	data, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return cfg, nil
		}
		return cfg, fmt.Errorf("config: read %s: %w", path, err)
	}

	if err := json.Unmarshal(data, &cfg); err != nil {
		return Default(), fmt.Errorf("config: parse %s: %w", path, err)
	}

	// Detect legacy v1 configs (no config_version) and migrate default always_sync -> on_demand once.
	// Also preserve default local_stream_notifications=true when loading older config files lacking the key.
	var rawFields map[string]json.RawMessage
	_ = json.Unmarshal(data, &rawFields)
	if _, hasNotif := rawFields["local_stream_notifications"]; !hasNotif {
		cfg.LocalStreamNotifications = true
	}

	var rawVersion struct {
		ConfigVersion int `json:"config_version"`
	}
	_ = json.Unmarshal(data, &rawVersion)
	migrated := false
	if rawVersion.ConfigVersion < CurrentConfigVersion {
		if cfg.ConnectionMode == ModeAlwaysSync {
			cfg.ConnectionMode = ModeOnDemand
		}
		cfg.ConfigVersion = CurrentConfigVersion
		migrated = true
	}

	norm := Normalize(cfg)
	if migrated {
		_ = Save(configDir, norm)
	}
	return norm, nil
}

// Save atomically persists cfg to <configDir>/config.json with 0600 permissions.
func Save(configDir string, cfg Config) error {
	if strings.TrimSpace(configDir) == "" {
		return errors.New("config: configDir is empty")
	}

	cfg = Normalize(cfg)
	data, err := json.MarshalIndent(cfg, "", "  ")
	if err != nil {
		return fmt.Errorf("config: marshal: %w", err)
	}
	data = append(data, '\n')

	path := filepath.Join(configDir, configFileName)
	return writeFileAtomic(path, data, 0o600)
}

// LoadOrCreateIdentity loads <configDir>/identity.key, or creates and persists a
// new identity at minLevel if missing. If the existing identity has a lower security
// level than minLevel, it is upgraded and persisted atomically.
// Private key material is never logged.
func LoadOrCreateIdentity(ctx context.Context, configDir string, minLevel int) (*identity.Identity, error) {
	if strings.TrimSpace(configDir) == "" {
		return nil, errors.New("config: configDir is empty")
	}
	if minLevel < 0 {
		minLevel = 0
	}

	path := filepath.Join(configDir, identityFileName)
	data, err := os.ReadFile(path)
	if err == nil {
		id, parseErr := identity.Parse(strings.TrimSpace(string(data)))
		if parseErr != nil {
			return nil, fmt.Errorf("config: parse identity file: %w", parseErr)
		}
		if id.SecurityLevel() < minLevel {
			upgraded, upErr := id.UpgradeToLevel(ctx, minLevel)
			if upErr != nil {
				return nil, fmt.Errorf("config: upgrade identity to level %d: %w", minLevel, upErr)
			}
			if err := saveIdentity(path, upgraded); err != nil {
				return nil, err
			}
			return upgraded, nil
		}
		return id, nil
	}
	if !errors.Is(err, os.ErrNotExist) {
		return nil, fmt.Errorf("config: read identity file: %w", err)
	}

	id, err := identity.Generate(ctx, minLevel)
	if err != nil {
		return nil, fmt.Errorf("config: generate identity at level %d: %w", minLevel, err)
	}
	if err := saveIdentity(path, id); err != nil {
		return nil, err
	}
	return id, nil
}

// UpgradeIdentity ensures the persisted identity in configDir reaches at least targetLevel.
func UpgradeIdentity(ctx context.Context, configDir string, targetLevel int) (*identity.Identity, error) {
	return LoadOrCreateIdentity(ctx, configDir, targetLevel)
}

func saveIdentity(path string, id *identity.Identity) error {
	exported := id.Export()
	if exported == "" {
		return errors.New("config: identity export returned empty string")
	}
	return writeFileAtomic(path, []byte(exported+"\n"), 0o600)
}

// writeFileAtomic writes data to a temporary file in the same directory, syncs it,
// and renames it into place with the requested permissions.
func writeFileAtomic(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return fmt.Errorf("config: create directory %s: %w", dir, err)
	}

	tmp, err := os.CreateTemp(dir, ".tmp-*")
	if err != nil {
		return fmt.Errorf("config: create temp file: %w", err)
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()

	if err := tmp.Chmod(perm); err != nil && runtime.GOOS != "windows" {
		_ = tmp.Close()
		return fmt.Errorf("config: chmod temp file: %w", err)
	}

	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("config: write temp file: %w", err)
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("config: sync temp file: %w", err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("config: close temp file: %w", err)
	}

	if err := os.Rename(tmpName, path); err != nil {
		// On some Windows filesystems, rename over an existing file can fail if
		// ReplaceFile semantics are unavailable; fall back to remove + rename.
		if runtime.GOOS == "windows" {
			_ = os.Remove(path)
			if err2 := os.Rename(tmpName, path); err2 == nil {
				cleanup = false
				return nil
			}
		}
		return fmt.Errorf("config: rename temp file to %s: %w", path, err)
	}
	cleanup = false
	return nil
}
