package config

import (
	"context"
	"os"
	"path/filepath"
	"reflect"
	"runtime"
	"testing"
	"time"

	"github.com/honeybbq/teamspeak-go/identity"
)

func TestDefaultAndLoadMissing(t *testing.T) {
	dir := t.TempDir()
	cfg, err := Load(dir)
	if err != nil {
		t.Fatalf("Load missing: %v", err)
	}
	want := Default()
	if !reflect.DeepEqual(cfg, want) {
		t.Fatalf("Load missing = %+v, want %+v", cfg, want)
	}
}

func TestSaveAndLoadRoundTrip(t *testing.T) {
	dir := t.TempDir()
	in := Config{
		ConnectionMode:    ModeOnDemand,
		AutoFollowChannel: false,
		AutoAcceptViewers: false,
		StunServers:       []string{"stun:stun.example.com:3478", "  "},
		TurnServers: []TurnServer{
			{
				URLs:       []string{"turn:turn.example.com:3478?transport=udp"},
				Username:   "alice",
				Credential: "secret",
			},
			{
				URLs: []string{"  "}, // dropped by Normalize
			},
		},
		NicknameSuffix: " [TV]",
	}

	if err := Save(dir, in); err != nil {
		t.Fatalf("Save: %v", err)
	}

	got, err := Load(dir)
	if err != nil {
		t.Fatalf("Load: %v", err)
	}

	if got.ConnectionMode != ModeOnDemand {
		t.Errorf("ConnectionMode = %q, want %q", got.ConnectionMode, ModeOnDemand)
	}
	if got.AutoFollowChannel {
		t.Errorf("AutoFollowChannel = true, want false")
	}
	if got.AutoAcceptViewers {
		t.Errorf("AutoAcceptViewers = true, want false")
	}
	if got.NicknameSuffix != " [TV]" {
		t.Errorf("NicknameSuffix = %q, want %q", got.NicknameSuffix, " [TV]")
	}
	if !reflect.DeepEqual(got.StunServers, []string{"stun:stun.example.com:3478"}) {
		t.Errorf("StunServers = %v", got.StunServers)
	}
	if len(got.TurnServers) != 1 || got.TurnServers[0].Username != "alice" {
		t.Errorf("TurnServers = %+v", got.TurnServers)
	}

	ice := got.ICEServers()
	if len(ice) != 2 {
		t.Fatalf("ICEServers len = %d, want 2: %+v", len(ice), ice)
	}
	if !reflect.DeepEqual(ice[0].URLs, []string{"stun:stun.example.com:3478"}) || ice[0].Username != "" {
		t.Errorf("ice[0] = %+v", ice[0])
	}
	if ice[1].Username != "alice" || ice[1].Credential != "secret" || len(ice[1].URLs) != 1 {
		t.Errorf("ice[1] = %+v", ice[1])
	}
}

func TestNormalizeInvalidMode(t *testing.T) {
	cfg := Normalize(Config{ConnectionMode: "bogus"})
	if cfg.ConnectionMode != ModeOnDemand {
		t.Errorf("ConnectionMode = %q, want %q", cfg.ConnectionMode, ModeOnDemand)
	}
	if len(cfg.StunServers) != 2 {
		t.Errorf("expected default StunServers, got %v", cfg.StunServers)
	}
}

func TestLegacyV1MigrationToOnDemand(t *testing.T) {
	dir := t.TempDir()
	// Legacy v1 config without config_version had always_sync as old default.
	legacy := `{"connection_mode":"always_sync","auto_follow_channel":true,"auto_accept_viewers":true}`
	if err := os.WriteFile(filepath.Join(dir, configFileName), []byte(legacy), 0o600); err != nil {
		t.Fatalf("write legacy config: %v", err)
	}

	migrated, err := Load(dir)
	if err != nil {
		t.Fatalf("Load legacy: %v", err)
	}
	if migrated.ConnectionMode != ModeOnDemand {
		t.Fatalf("migrated ConnectionMode = %q, want %q", migrated.ConnectionMode, ModeOnDemand)
	}
	if migrated.ConfigVersion != CurrentConfigVersion {
		t.Fatalf("migrated ConfigVersion = %d, want %d", migrated.ConfigVersion, CurrentConfigVersion)
	}
	if !migrated.BorderlessCapture {
		t.Fatalf("expected BorderlessCapture default true after migration")
	}

	// Explicit user choice of always_sync in v2 must be preserved on reload.
	migrated.ConnectionMode = ModeAlwaysSync
	if err := Save(dir, migrated); err != nil {
		t.Fatalf("Save v2 always_sync: %v", err)
	}
	reloaded, err := Load(dir)
	if err != nil {
		t.Fatalf("Reload v2 always_sync: %v", err)
	}
	if reloaded.ConnectionMode != ModeAlwaysSync {
		t.Fatalf("reloaded v2 ConnectionMode = %q, want %q", reloaded.ConnectionMode, ModeAlwaysSync)
	}
	if !reloaded.LocalStreamNotifications {
		t.Fatalf("expected LocalStreamNotifications default true after migration")
	}

	// Explicit false for local_stream_notifications must persist across reloads.
	reloaded.LocalStreamNotifications = false
	if err := Save(dir, reloaded); err != nil {
		t.Fatalf("Save local_stream_notifications=false: %v", err)
	}
	reloadedOff, err := Load(dir)
	if err != nil {
		t.Fatalf("Reload local_stream_notifications=false: %v", err)
	}
	if reloadedOff.LocalStreamNotifications {
		t.Fatalf("expected LocalStreamNotifications=false to persist, got true")
	}
}

func TestLoadOrCreateAndUpgradeIdentity(t *testing.T) {
	dir := t.TempDir()
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()

	id1, err := LoadOrCreateIdentity(ctx, dir, 8)
	if err != nil {
		t.Fatalf("LoadOrCreateIdentity(8): %v", err)
	}
	if id1.SecurityLevel() < 8 {
		t.Fatalf("SecurityLevel = %d, want >= 8", id1.SecurityLevel())
	}

	keyPath := filepath.Join(dir, identityFileName)
	st, err := os.Stat(keyPath)
	if err != nil {
		t.Fatalf("stat identity.key: %v", err)
	}
	if runtime.GOOS != "windows" && st.Mode().Perm() != 0o600 {
		t.Errorf("identity.key mode = %o, want 0600", st.Mode().Perm())
	}

	// Reloading returns the exact same identity (same UID & offset).
	id2, err := LoadOrCreateIdentity(ctx, dir, 8)
	if err != nil {
		t.Fatalf("reload LoadOrCreateIdentity: %v", err)
	}
	if id2.UID(identity.UIDSHA256) != id1.UID(identity.UIDSHA256) {
		t.Fatalf("reloaded UID = %q, want %q", id2.UID(identity.UIDSHA256), id1.UID(identity.UIDSHA256))
	}
	if id2.Offset() != id1.Offset() {
		t.Fatalf("reloaded Offset = %d, want %d", id2.Offset(), id1.Offset())
	}

	// Upgrading raises security level while preserving the same key/UID.
	target := max(id1.SecurityLevel()+1, 10)
	id3, err := UpgradeIdentity(ctx, dir, target)
	if err != nil {
		t.Fatalf("UpgradeIdentity(%d): %v", target, err)
	}
	if id3.SecurityLevel() < target {
		t.Fatalf("upgraded SecurityLevel = %d, want >= %d", id3.SecurityLevel(), target)
	}
	if id3.UID(identity.UIDSHA256) != id1.UID(identity.UIDSHA256) {
		t.Fatalf("upgraded UID changed: got %q, want %q", id3.UID(identity.UIDSHA256), id1.UID(identity.UIDSHA256))
	}

	// Confirm upgraded offset persisted to disk.
	id4, err := LoadOrCreateIdentity(ctx, dir, 8)
	if err != nil {
		t.Fatalf("reload after upgrade: %v", err)
	}
	if id4.SecurityLevel() < target || id4.Offset() != id3.Offset() {
		t.Fatalf("persisted upgrade mismatch: level=%d offset=%d want level>=%d offset=%d",
			id4.SecurityLevel(), id4.Offset(), target, id3.Offset())
	}
}

func TestMigrateLegacyConfigDir(t *testing.T) {
	parent := t.TempDir()
	legacyDir := filepath.Join(parent, "ts6stream")
	newDir := filepath.Join(parent, "ts3streambridge")
	if err := os.MkdirAll(legacyDir, 0o700); err != nil {
		t.Fatalf("mkdir legacy: %v", err)
	}
	legacyCfg := `{"config_version":2,"connection_mode":"on_demand","auto_follow_channel":false,"auto_accept_viewers":true,"borderless_capture":true,"local_stream_notifications":false,"nickname_suffix":" [Live]"}`
	if err := os.WriteFile(filepath.Join(legacyDir, configFileName), []byte(legacyCfg), 0o600); err != nil {
		t.Fatalf("write legacy config: %v", err)
	}
	if err := os.WriteFile(filepath.Join(legacyDir, identityFileName), []byte("0Vtest-legacy-key\n"), 0o600); err != nil {
		t.Fatalf("write legacy identity: %v", err)
	}

	migrated, err := MigrateLegacyConfigDir(newDir)
	if err != nil {
		t.Fatalf("MigrateLegacyConfigDir: %v", err)
	}
	if len(migrated) != 2 {
		t.Fatalf("migrated = %v, want 2 files", migrated)
	}

	cfg, err := Load(newDir)
	if err != nil {
		t.Fatalf("Load migrated: %v", err)
	}
	if cfg.AutoFollowChannel || cfg.LocalStreamNotifications || cfg.NicknameSuffix != " [Live]" {
		t.Fatalf("unexpected migrated config: %+v", cfg)
	}

	// Running migration a second time must be a no-op and preserve newer values.
	cfg.NicknameSuffix = " [Bridge]"
	if err := Save(newDir, cfg); err != nil {
		t.Fatalf("Save updated: %v", err)
	}
	migrated2, err := MigrateLegacyConfigDir(newDir)
	if err != nil {
		t.Fatalf("MigrateLegacyConfigDir second run: %v", err)
	}
	if len(migrated2) != 0 {
		t.Fatalf("expected 0 files on second migration, got %v", migrated2)
	}
	reloaded, err := Load(newDir)
	if err != nil {
		t.Fatalf("Load after second migration: %v", err)
	}
	if reloaded.NicknameSuffix != " [Bridge]" {
		t.Fatalf("second migration overwrote existing config: got %q", reloaded.NicknameSuffix)
	}
}
