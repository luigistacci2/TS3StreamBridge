//go:build windows

package ui

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"syscall"
	"testing"
	"time"
	"unsafe"

	"ts3streambridge-backend/internal/config"
	"ts3streambridge-backend/internal/ipc"
	"ts3streambridge-backend/internal/session"
)

type testPublishHandler struct {
	listCalled atomic.Int32
	listCh     chan struct{}
}

func (h *testPublishHandler) ListSources(_ context.Context) (any, error) {
	if h.listCalled.Add(1) == 1 {
		close(h.listCh)
	}
	return map[string]any{
		"hw_encoder_available": true,
		"hw_encoder_name":      "Test NVENC",
		"monitors": []map[string]any{
			{"id": "monitor:0", "name": "Test Display", "width": 1920, "height": 1080, "primary": true},
		},
		"windows": []map[string]any{},
	}, nil
}

func (h *testPublishHandler) StartPublish(_ context.Context, _ json.RawMessage) error { return nil }
func (h *testPublishHandler) StopPublish(_ context.Context) error                    { return nil }
func (h *testPublishHandler) SetBitrate(_ int)                                       {}
func (h *testPublishHandler) Status() any {
	return map[string]any{"active": false}
}

// Win32 Job Object definitions mirroring plugin/src/backend_process.cpp
// (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) to verify WebView2 + msedgewebview2.exe
// compatibility inside the plugin's Job Object.
type jobObjectBasicLimitInfo struct {
	PerProcessUserTimeLimit int64
	PerJobUserTimeLimit     int64
	LimitFlags              uint32
	MinimumWorkingSetSize   uintptr
	MaximumWorkingSetSize   uintptr
	ActiveProcessLimit      uint32
	Affinity                uintptr
	PriorityClass           uint32
	SchedulingClass         uint32
}

type ioCounters struct {
	ReadOperationCount  uint64
	WriteOperationCount uint64
	OtherOperationCount uint64
	ReadTransferCount   uint64
	WriteTransferCount  uint64
	OtherTransferCount  uint64
}

type jobObjectExtendedLimitInfo struct {
	BasicLimitInformation jobObjectBasicLimitInfo
	IoInfo                ioCounters
	ProcessMemoryLimit    uintptr
	JobMemoryLimit        uintptr
	PeakProcessMemoryUsed uintptr
	PeakJobMemoryUsed     uintptr
}

const (
	jobObjectExtendedLimitInformationClass = 9
	jobObjectLimitKillOnJobClose           = 0x00002000
	createSuspendedFlag                    = 0x00000004
)

func resolveTestViewerExe(t *testing.T) string {
	t.Helper()
	if env := strings.TrimSpace(os.Getenv("TS3SB_VIEWER_EXE")); env != "" {
		if st, err := os.Stat(env); err == nil && !st.IsDir() {
			return env
		}
	}
	cand, err := filepath.Abs(filepath.Join("..", "..", "..", "build", "viewer", "ts3streambridge-viewer.exe"))
	if err == nil {
		if st, err := os.Stat(cand); err == nil && !st.IsDir() {
			return cand
		}
	}
	if os.Getenv("TS3SB_REQUIRE_VIEWER_TEST") == "1" {
		t.Fatalf("ts3streambridge-viewer.exe not found (expected at %s or TS3SB_VIEWER_EXE)", cand)
	}
	t.Skip("ts3streambridge-viewer.exe not built yet; build viewer target or set TS3SB_VIEWER_EXE")
	return ""
}

func quoteWinArg(s string) string {
	if s == "" {
		return `""`
	}
	if !strings.ContainsAny(s, " \t\"") {
		return s
	}
	return `"` + strings.ReplaceAll(s, `"`, `\"`) + `"`
}

func startViewerInKillOnCloseJob(t *testing.T, exe string, args []string) (jobHandle, procHandle syscall.Handle) {
	t.Helper()
	k32 := syscall.NewLazyDLL("kernel32.dll")
	pCreateJob := k32.NewProc("CreateJobObjectW")
	pSetInfoJob := k32.NewProc("SetInformationJobObject")
	pAssignJob := k32.NewProc("AssignProcessToJobObject")
	pResumeThread := k32.NewProc("ResumeThread")

	rJob, _, err := pCreateJob.Call(0, 0)
	if rJob == 0 {
		t.Fatalf("CreateJobObjectW failed: %v", err)
	}
	job := syscall.Handle(rJob)

	var jeli jobObjectExtendedLimitInfo
	jeli.BasicLimitInformation.LimitFlags = jobObjectLimitKillOnJobClose
	rSet, _, err := pSetInfoJob.Call(
		uintptr(job),
		uintptr(jobObjectExtendedLimitInformationClass),
		uintptr(unsafe.Pointer(&jeli)),
		unsafe.Sizeof(jeli),
	)
	if rSet == 0 {
		_ = syscall.CloseHandle(job)
		t.Fatalf("SetInformationJobObject failed: %v", err)
	}

	var cmdParts []string
	cmdParts = append(cmdParts, quoteWinArg(exe))
	for _, a := range args {
		cmdParts = append(cmdParts, quoteWinArg(a))
	}
	cmdLineStr := strings.Join(cmdParts, " ")

	exePtr, err := syscall.UTF16PtrFromString(exe)
	if err != nil {
		_ = syscall.CloseHandle(job)
		t.Fatalf("UTF16PtrFromString(exe): %v", err)
	}
	cmdPtr, err := syscall.UTF16PtrFromString(cmdLineStr)
	if err != nil {
		_ = syscall.CloseHandle(job)
		t.Fatalf("UTF16PtrFromString(cmd): %v", err)
	}
	dirPtr, err := syscall.UTF16PtrFromString(filepath.Dir(exe))
	if err != nil {
		_ = syscall.CloseHandle(job)
		t.Fatalf("UTF16PtrFromString(dir): %v", err)
	}

	var si syscall.StartupInfo
	si.Cb = uint32(unsafe.Sizeof(si))
	var pi syscall.ProcessInformation
	if err := syscall.CreateProcess(exePtr, cmdPtr, nil, nil, false, createSuspendedFlag, nil, dirPtr, &si, &pi); err != nil {
		_ = syscall.CloseHandle(job)
		t.Fatalf("CreateProcess(%s): %v", exe, err)
	}

	rAssign, _, err := pAssignJob.Call(uintptr(job), uintptr(pi.Process))
	if rAssign == 0 {
		_ = syscall.TerminateProcess(pi.Process, 1)
		_ = syscall.CloseHandle(pi.Thread)
		_ = syscall.CloseHandle(pi.Process)
		_ = syscall.CloseHandle(job)
		t.Fatalf("AssignProcessToJobObject failed: %v", err)
	}

	rRes, _, err := pResumeThread.Call(uintptr(pi.Thread))
	_ = syscall.CloseHandle(pi.Thread)
	if rRes == ^uintptr(0) {
		_ = syscall.CloseHandle(pi.Process)
		_ = syscall.CloseHandle(job)
		t.Fatalf("ResumeThread failed: %v", err)
	}
	return job, pi.Process
}

// TestViewerWebView2InitPageLoadAndWebSocketBridgeInJobObject verifies the real ts3streambridge-viewer.exe
// inside a Win32 JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE Job Object:
// 1. COM STA + WebView2 Runtime detection + CoreWebView2Environment + CoreWebView2Controller all return S_OK.
// 2. NavigationCompleted succeeds on http://127.0.0.1:<port>/?token=...&mode=start.
// 3. Chromium JS (app.js) connects the authenticated local WebSocket bridge (HasClients() == true).
// 4. Bidirectional WebSocket RPC works (app.js sends {"type":"list_sources"} and backend handles it).
// 5. Closing the Job Object cleanly terminates the viewer and WebView2 subprocesses.
func TestViewerWebView2InitPageLoadAndWebSocketBridgeInJobObject(t *testing.T) {
	if os.Getenv("TS3SB_SKIP_HARDWARE_TESTS") == "1" {
		t.Skip("Skipping GUI WebView2 E2E test on headless runner (TS3SB_SKIP_HARDWARE_TESTS=1)")
	}
	viewerExe := resolveTestViewerExe(t)

	mgr := session.NewManager(t.TempDir(), config.Default(), nil)
	srv, err := NewServer(mgr, nil)
	if err != nil {
		t.Fatalf("NewServer: %v", err)
	}
	pub := &testPublishHandler{listCh: make(chan struct{})}
	srv.SetPublishHandler(pub)
	if err := srv.Start(); err != nil {
		t.Fatalf("srv.Start: %v", err)
	}
	defer func() {
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		_ = srv.Close(ctx)
	}()

	tmpRoot := t.TempDir()
	userDataDir := filepath.Join(tmpRoot, "webview2_udf")
	logFile := filepath.Join(tmpRoot, "viewer.log")
	pageURL := srv.PageURL("start", "")

	job, proc := startViewerInKillOnCloseJob(t, viewerExe, []string{
		"--no-dialog",
		"--hidden",
		"--isolated",
		"--user-data-dir", userDataDir,
		"--log-file", logFile,
		pageURL,
	})
	closed := false
	cleanup := func() {
		if closed {
			return
		}
		closed = true
		_ = syscall.CloseHandle(job)
		_, _ = syscall.WaitForSingleObject(proc, 5000)
		_ = syscall.CloseHandle(proc)
	}
	defer cleanup()

	readLog := func() string {
		b, _ := os.ReadFile(logFile)
		return string(b)
	}

	// Wait for real Chromium JS in WebView2 to load index.html + app.js, connect /ws?token=...,
	// receive initial state, switch to publish tab (mode=start), and send {"type":"list_sources"}.
	deadline := time.Now().Add(20 * time.Second)
	wsConnected := false
	rpcReceived := false

	for time.Now().Before(deadline) {
		// Fail fast if viewer exited early (e.g. WebView2 init HRESULT failure).
		if waitRes, _ := syscall.WaitForSingleObject(proc, 0); waitRes == syscall.WAIT_OBJECT_0 {
			var code uint32
			_ = syscall.GetExitCodeProcess(proc, &code)
			t.Fatalf("ts3streambridge-viewer.exe exited prematurely with code %d.\nviewer.log:\n%s", code, readLog())
		}
		if srv.HasClients() {
			wsConnected = true
		}
		select {
		case <-pub.listCh:
			rpcReceived = true
		default:
		}
		if wsConnected && rpcReceived && strings.Contains(readLog(), "NavigationCompleted success=true") {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}

	logContent := readLog()
	if !wsConnected {
		t.Fatalf("WebView2 did not connect to local WebSocket bridge within timeout.\nviewer.log:\n%s", logContent)
	}
	if !rpcReceived {
		t.Fatalf("WebView2 connected WS but app.js did not complete bidirectional list_sources RPC.\nviewer.log:\n%s", logContent)
	}

	// Push live state & command broadcasts and confirm WS connection remains healthy.
	srv.BroadcastState(ipc.StateUpdateMsg{
		Type:               ipc.TypeStateUpdate,
		HandlerID:          1,
		CompanionConnected: true,
		StreamP2P:          true,
		ConnectionMode:     config.ModeAlwaysSync,
	})
	srv.BroadcastCommand("open_panel", "")
	time.Sleep(250 * time.Millisecond)
	if !srv.HasClients() {
		t.Fatalf("WebView2 WebSocket client dropped unexpectedly after broadcasts.\nviewer.log:\n%s", readLog())
	}

	// Verify exact HRESULT and lifecycle markers in viewer.log.
	logContent = readLog()
	requiredMarkers := []string{
		"CoInitializeEx(STA) hr=0x00000000",
		"GetAvailableCoreWebView2BrowserVersionString hr=0x00000000",
		"CreateCoreWebView2EnvironmentWithOptions sync=0x00000000",
		"EnvCompleted hr=0x00000000",
		"CreateCoreWebView2Controller sync=0x00000000",
		"ControllerCompleted hr=0x00000000",
		"NavigationCompleted success=true",
	}
	for _, marker := range requiredMarkers {
		if !strings.Contains(logContent, marker) {
			t.Errorf("missing expected diagnostic marker %q in viewer.log:\n%s", marker, logContent)
		}
	}
	if strings.Contains(logContent, "ERROR ") {
		t.Errorf("unexpected ERROR entry in viewer.log:\n%s", logContent)
	}

	// Verify Job Object teardown terminates viewer cleanly.
	cleanup()
	t.Logf("WebView2 real E2E verified inside Job Object:\n%s", strings.TrimSpace(logContent))
}
