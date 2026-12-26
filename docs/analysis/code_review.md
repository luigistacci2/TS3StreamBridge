# Security, Concurrency & ABI Code Review (Historical Audit)

Strict read-only code review of the 13 specified TS3StreamBridge files, prioritized by severity. No files were modified.

---

### Critical

1. **Stack/Heap Use-After-Free from Asynchronous `CancelIoEx` Without Waiting**
   - [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L174-L216), [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L244-L250), [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L295-L361)
   - `CancelIoEx` only *requests* cancellation; the Windows kernel can still write the `IO_STATUS_BLOCK` into `OVERLAPPED` (`wov`, `connOv`, `readOv`) and the I/O buffer (`payload`, `chunk`) until `GetOverlappedResult(..., TRUE)` completes. `waitOverlapped()` and `runLoop()` immediately close the event handle and destroy the stack `OVERLAPPED`/buffer after `CancelIoEx`, risking kernel-driven stack corruption.

2. **Guaranteed Backend Panic (`send on closed channel`) During Viewer Disconnect**
   - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L576-L589), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L686-L696)
   - `viewerPeer.OnClosed` calls `closeGathered()` **before** `pc.Close()` (and concurrently with Pion's ICE gathering goroutine), while `pc.OnICECandidate` sends `gathered <- c.ToJSON()` with no synchronization or closed guard. Any ICE candidate emitted concurrently with or after `OnClosed` panics and crashes `ts3streambridge-backend.exe`.

3. **Handle Use-After-Close / Kernel Handle-Reuse Race in Named Pipe Client**
   - [backend/internal/ipc/pipe_windows.go](../../backend/internal/ipc/pipe_windows.go#L31-L114)
   - `overlappedPipe.Close()` calls `CancelIoEx` and `windows.CloseHandle(p.handle)` without acquiring `readMu`/`writeMu` or waiting for in-flight `Read()`/`Write()` calls to return. A concurrent `Read`/`Write` that already passed `p.closed.Load()` can invoke `ReadFile`/`WriteFile`/`GetOverlappedResult` on a closed handle—or on an unrelated handle after Windows reuses the handle value.

4. **Stack Use-After-Free in Detached `ctrlThread` on Capture Exit**
   - [capture/src/main.cpp](../../capture/src/main.cpp#L308-L324), [capture/src/main.cpp](../../capture/src/main.cpp#L368-L374)
   - `ctrlThread` captures local stack variables `running` and `encoder` by reference (`[&]`) and is detached (`ctrlThread.detach()`) right before `main()` destroys them and calls `MFShutdown()` / `winrt::uninit_apartment()`. When capture exits via `capture.isClosed()` while stdin is still open, incoming stdin data or EOF during teardown writes to destroyed stack objects.

---

### High

5. **Async H.264 MFT Permanently Stalls on Any Transient Frame Error**
   - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L446-L520)
   - `encodeTexture()` decrements `asyncNeedInputCount_` **before** `convertBgraToNv12`, `MFCreateSample`, `CreateTexture2D`, `MFCreateDXGISurfaceBuffer`, and `submitInputSample`. Any failure (e.g., 0×0 minimized window or transient resize) returns `false` without calling `ProcessInput`, permanently leaking an `METransformNeedInput` credit. Once NVENC's few credits reach 0, every subsequent frame is silently dropped forever.

6. **Async MFT `ProcessOutput` Contract Violation & Shutdown Thread Race**
   - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L533-L574), [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L599-L600), [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L164-L176)
   - On `METransformHaveOutput`, `asyncEventLoop()` calls `drainSyncOutputs()`, which loops `ProcessOutput()` until `MF_E_TRANSFORM_NEED_MORE_INPUT`. Per the Media Foundation Async MFT contract, `ProcessOutput` must be called **exactly once** per `METransformHaveOutput` event; looping can desynchronize the event queue or trigger `E_UNEXPECTED`/deadlock on HW MFTs.
   - `shutdown()` sets `running_ = false` *before* sending `MFT_MESSAGE_NOTIFY_END_OF_STREAM` / `MFT_MESSAGE_COMMAND_DRAIN`, causing `asyncThread_` to exit without draining and racing `ProcessMessage` against concurrent `GetEvent`/`ProcessOutput`.

7. **Invalid D3D11 `VideoProcessorSetOutputTargetRect(vp, TRUE, nullptr)` Call**
   - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L394)
   - Passing `Enable = TRUE` with `pRect = nullptr` violates the D3D11 API contract (to disable the target rect and render to the full surface, `Enable` must be `FALSE`; otherwise pass a valid `{0, 0, cfg_.width, cfg_.height}` rect). Drivers may treat this as invalid/empty and fail `VideoProcessorBlt` or output black frames.

8. **H.264 Profile/Level Mismatch Between Encoder and TS6 WebRTC SDP (Interop Pitfall)**
   - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L301-L315), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L761-L785), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L800-L806)
   - `H264Encoder::configureMft()` falls back to `eAVEncH264VProfile_Main` (CABAC), whereas `publisher.go` only negotiates Constrained Baseline / Baseline Level 3.1 (`42e01f` / `42001f`). Emitting Main-profile CABAC bitstreams under a Baseline SDP causes strict WebRTC/TS6 decoders to fail or corrupt playback.

9. **Use-After-Free Race on `WgcCapture::Impl::stop()` With Free-Threaded WinRT Callbacks**
   - [capture/src/wgc_capture.cpp](../../capture/src/wgc_capture.cpp#L69-L125)
   - `CreateFreeThreaded` invokes `FrameArrived` on WinRT threadpool threads. Revoking the token in `stop()` does not wait for an in-flight callback that already passed `if (!active.load())`. `stop()` immediately nulls `framePool`/`winrtDevice` and returns, allowing `WgcCapture::Impl` (and `main.cpp`'s `onFrame` references to `texMu`/`latestTex`/`dev`/`ctx`) to be destroyed while the callback is still executing.

10. **COM `IUnknown::Release()` Called After `CoUninitialize()` in Audio Capture**
    - [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L160-L172), [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L219-L241), [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L318)
    - `ComPtr<IAudioClient> client` and `ComPtr<IAudioCaptureClient> captureClient` remain in scope until function return, so their destructors call `Release()` **after** `CoUninitialize()` has torn down the COM apartment on lines 219, 233, 240, and 318 (undefined behavior / crash on thread exit).

11. **Viewer Security: Arbitrary URL Navigation via `WM_COPYDATA` & Localhost Origin Bypass**
    - [viewer/src/main.cpp](../../viewer/src/main.cpp#L416-L430), [viewer/src/main.cpp](../../viewer/src/main.cpp#L349-L360), [viewer/src/main.cpp](../../viewer/src/main.cpp#L450)
    - `WM_COPYDATA` does not validate `url` at all; any local process can locate `TS3StreamBridgeViewerWindow` and navigate WebView2 to arbitrary `file://`, `javascript:`, or remote `https://` URLs.
    - Both `wWinMain` and `PermissionHandler` check `rfind(L"http://127.0.0.1:", 0) == 0 || rfind(L"http://localhost:", 0) == 0`, which is bypassed by URL userinfo (e.g., `http://localhost:80@evil.example/`) and grants **all** WebView2 permissions (camera, mic, clipboard, etc.) to **any** port on localhost instead of pinning to the exact backend origin.

12. **Double / Concurrent `cmd.Wait()` Data Race in Publisher**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L429-L441), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L525-L530)
    - When `ts3streambridge-capture.exe` exits naturally, `pumpFrames()` calls `cmd.Wait()` (L526) and immediately calls `p.Stop(sctx)` (L528), which spawns a goroutine calling `cmd.Wait()` a **second time** (L432) — and races directly with an explicit `Stop()` call.

13. **Concurrent `Publisher.Start()` Leaks Capture Processes and Published TS6 Streams**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L193-L335)
    - `Start()` runs without holding `p.mu` across `EnsureConnected`, `cmd.Start()`, and `streams.Publish()`, only locking at L306. Overlapping calls (e.g., rapid UI clicks) spawn multiple capture processes and TS6 publications, overwriting `p.pub`/`p.cmd`/`p.cancelRun` and leaking the earlier ones permanently.

14. **Unsynchronized `g_pipe` / `g_backend` Lifetime & `writeWakeEvent_` Handle Race in TS3 Plugin**
    - [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L90-L91), [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L312-L364), [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L562-L591)
    - [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L111-L145)
    - [plugin/src/backend_process.cpp](../../plugin/src/backend_process.cpp#L53-L148)
    - `ts3plugin_offersConfigure()` returns `PLUGIN_OFFERS_CONFIGURE_NEW_THREAD`, so `ts3plugin_configure()` executes `sendUiAction()` on a separate thread without locking `g_pipe` or `g_backend`. This races with `ts3plugin_shutdown()` (`reset()`), can restart `g_backend` during shutdown (since `BackendProcess::stop()` drops `mu_` before waiting), and lets `PipeServer::sendLine()` call `SetEvent(writeWakeEvent_)` concurrently with `PipeServer::stop()` calling `CloseHandle(writeWakeEvent_)`.

15. **TS3 Plugin Calls SDK Functions From Non-Main Worker Thread & Floods IPC Queue on Large Servers**
    - [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L366-L465), [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L478-L479), [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L783-L819)
    - [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L137-L139)
    - `PipeServer`'s background thread invokes `syncAlreadyConnectedServers()` and `handleBackendMessage()`, calling UI/client TS3 SDK functions (`printMessageToCurrentTab`, `requestInfoUpdate`, `getServerConnectionHandlerList`, `getClientList`, etc.) off the TS3 main thread.
    - Every client move/subscription event calls `sendClientsSnapshot()`, enumerating and serializing *all* clients on the server. On servers with >256 clients, initial subscription bursts produce $O(N^2)$ SDK traffic and overflow `PipeServer`'s 256-entry `sendQueue_`, evicting the front (`server_connected`) before the backend connects.

16. **Remote BBCode Injection & Multi-Tab Collision in TS3 Info Pane**
    - [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L677-L725), [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L406-L419)
    - `ts3plugin_infoData()` interpolates untrusted remote `st.name` directly into TS3 BBCode (`[color=green][b]LIVE[/b][/color] ...`), allowing any streamer to inject `[img]` beacons (IP leak) or `[url]` tags into viewers' TS3 client info panes.
    - `PLUGIN_CLIENT` and `PLUGIN_CHANNEL` branches in `ts3plugin_infoData()` omit the `g_cache.handlerId == serverConnectionHandlerID` check (unlike `PLUGIN_SERVER`), displaying false LIVE indicators on other connected server tabs with matching `clid`/`channelId`.

17. **Leaked Viewer `PeerConnection`s on ICE Failure & Trickle ICE Failure/Leak**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L611-L647), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L700-L718)
    - `pc.OnICEConnectionStateChange` never handles `Failed`/`Closed`, leaking dead `PeerConnection`s and inflating `ViewerCount` if TS6 misses `PeerClosed`.
    - Replacing an existing viewer (`p.viewers[clid]`) or failing `req.Accept` never calls `closeGathered()`, leaving trickle goroutines alive until `runCtx` ends; conversely, a single transient `SendCandidate` error at L714 exits the trickle goroutine permanently and drops all subsequent candidates.
    - `viewerPeer.OnAnswer`/`OnCandidate`/`OnClosed` are registered *after* `req.Accept()` and `p.emitStatus()`, and `pub.OnRequest`/`OnEnded` *after* `streams.Publish()`, risking missed early signaling events if `teamspeak-go` does not buffer pre-registration events.

---

### Medium

18. **Named Pipe Security Fails Open & Lacks `FILE_FLAG_FIRST_PIPE_INSTANCE`**
    - [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L147-L172)
    - If `buildCurrentUserSecurityDescriptor()` fails, `createSecurePipeInstance()` silently falls back to `nullptr` (default DACL) instead of failing closed, and omits `FILE_FLAG_FIRST_PIPE_INSTANCE` when calling `CreateNamedPipeW`.

19. **`AutoAcceptViewers == false` Setting Is Silently Ignored (Privacy Pitfall)**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L546-L550)
    - Even when `cfg.AutoAcceptViewers` is `false`, `handleJoinRequest()` logs a notice and unconditionally accepts the viewer, streaming the user's screen without consent.

20. **Stale `OnEnded` / `pumpFrames` Can Tear Down a Newly Started Stream**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L345-L353), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L525-L530)
    - Neither callback checks `p.pub == pub` / `p.cmd == cmd` before calling `p.Stop(sctx)`. A delayed `OnEnded` or `pumpFrames` exit from stream 1 will stop stream 2.

21. **A/V Sync Drift Under Frame Drops & Silent Audio Keepalive**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L492-L505), [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L465-L467), [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L623)
    - [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L261-L313)
    - Video uses fixed `Duration: time.Second / time.Duration(opts.FPS)` (ignoring `frame.TimestampUs`), so any capture/encode slowdowns retard the video RTP clock relative to audio.
    - Audio silence keepalive resets `lastEmit = now` after 10–20ms Windows wait granularity (emitting slower than every 20ms while stamping 20ms durations), leaves unencoded `<20ms` residue in `pcmAccum` across silence gaps (audio pop on resume), and never recovers from `AUDCLNT_E_DEVICE_INVALIDATED` when the default playback device changes.

22. **Uncaught WinRT Exceptions in WGC `FrameArrived` Callback**
    - [capture/src/wgc_capture.cpp](../../capture/src/wgc_capture.cpp#L73-L98)
    - `TryGetNextFrame()`, `framePool.Recreate()`, and `surface.as<...>()` are not wrapped in `try/catch`; a device reset or window close/minimize error throws across the WinRT callback and terminates the capture worker.

23. **Unchecked `CreateEventW` / `SetEventHandle` in WASAPI Process Loopback**
    - [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L224-L227)
    - If `CreateEventW` returns `nullptr` or `client->SetEventHandle` fails, `WaitForMultipleObjects` fails immediately on every iteration (tight spin) or `client->Start()` fails silently.

24. **Lost Forced Keyframes, Odd NV12 Letterbox Offsets, and Per-Frame GPU Texture Churn**
    - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L438-L455): `forceKeyframe_.exchange(false)` and `CODECAPI_AVEncVideoForceKeyFrame` execute before verifying `asyncNeedInputCount_ > 0` or `convertBgraToNv12`; if that frame drops, the PLI/new-viewer IDR request is lost.
    - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L379-L387): `offX`/`offY` are not aligned to even pixels (`& ~1`), misaligning 4:2:0 NV12 chroma.
    - [capture/src/main.cpp](../../capture/src/main.cpp#L338) & [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L474): Both allocate and destroy full-resolution GPU `ID3D11Texture2D` surfaces on every single frame (120 allocations/sec at 60 FPS) instead of reusing pooled textures.

25. **Visible Console Window Flash When Spawning `ts3streambridge-capture.exe`**
    - [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L181), [backend/internal/publisher/publisher.go](../../backend/internal/publisher/publisher.go#L267)
    - `exec.CommandContext` does not set `SysProcAttr{HideWindow: true}` / `CREATE_NO_WINDOW`, causing a console window to flash when windowless `ts3streambridge-backend.exe` runs `--list-sources` or starts capture.

26. **WebView2 Lifecycle Races & Fullscreen State Bug**
    - [viewer/src/main.cpp](../../viewer/src/main.cpp#L416-L426): `WM_COPYDATA` arriving before async `initWebView` sets `g_webview` drops the navigation URL instead of updating `g_initialUrl`.
    - [viewer/src/main.cpp](../../viewer/src/main.cpp#L282-L390): If the window is destroyed before async WebView2 creation completes, callbacks still run against the destroyed `hwnd` and leak `g_controller`/`g_webview`.
    - [viewer/src/main.cpp](../../viewer/src/main.cpp#L240-L255): `setFullscreen(true)` flips `g_isFullscreen = true` before checking `GetMonitorInfoW`; if it fails, state desynchronizes and exiting fullscreen restores stale style/placement.

27. **Brittle 400 ms Discovery Sleep & Synchronous UI Launch on IPC Read Loop**
    - [backend/cmd/ts3streambridge-backend/main.go](../../backend/cmd/ts3streambridge-backend/main.go#L245-L247), [backend/cmd/ts3streambridge-backend/main.go](../../backend/cmd/ts3streambridge-backend/main.go#L328-L350)
    - `ActionWatchClient` uses a hardcoded 400 ms sleep after `RefreshStreams`, causing false "No active TS6 stream found" failures on higher-latency TS6 servers.
    - `OnUIAction` calls `launcher.OpenOrCommand()` synchronously inside `ipcClient.ReadLoop`, blocking all incoming IPC (including `shutdown`) if viewer startup/focus stalls.

28. **Stale Pre-Disconnect IPC Queue & Silent Write Drop**
    - [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L188-L221), [plugin/src/pipe_server.cpp](../../plugin/src/pipe_server.cpp#L335-L343)
    - `sendQueue_` is not purged across backend reconnects (flushing stale actions/credentials ahead of fresh sync), and `flushPendingWrites` silently drops a popped message on `WriteFile` failure without marking the connection dead.

---

### Low

29. **Missing `IMFShutdown::Shutdown()` When HW MFT Init Falls Back to SW**
    - [capture/src/h264_encoder.cpp](../../capture/src/h264_encoder.cpp#L118-L126)
    - Resetting `mft_` without calling `IMFShutdown::Shutdown()` on an activated HW/async MFT leaks internal MF worker threads and DXGI references.

30. **Embedded NUL Bytes in Enumerated Window Titles**
    - [capture/src/sources.cpp](../../capture/src/sources.cpp#L70-L81)
    - `GetWindowTextW`'s actual copied length is ignored; `wTitle.resize(titleLen)` embeds `\0` (`\u0000` in JSON) if the title shrinks or the window closes between `GetWindowTextLengthW` and `GetWindowTextW`.

31. **JSON Parser Surrogate Pair & Integer Parsing Edge Cases**
    - [plugin/src/json_util.h](../../plugin/src/json_util.h#L69-L95), [plugin/src/json_util.h](../../plugin/src/json_util.h#L183-L193)
    - `\uXXXX` does not combine UTF-16 surrogate pairs (emits invalid 3-byte CESU-8 surrogates), and `getJsonUInt64` accepts trailing garbage (e.g. `123abc`) because it does not check `*endPtr == '\0'`.

32. **WebView2 `F11`/`ESC` Swallowed by Child HWND**
    - [viewer/src/main.cpp](../../viewer/src/main.cpp#L406-L415)
    - Once WebView2 has keyboard focus, `WM_KEYDOWN` goes to the WebView2 child window rather than `WndProc`; native fullscreen hotkeys require `ICoreWebView2Controller::add_AcceleratorKeyPressed` or JS forwarding.

33. **Minor Lifecycle / Telemetry Cleanups**
    - [backend/cmd/ts3streambridge-backend/main.go](../../backend/cmd/ts3streambridge-backend/main.go#L148-L155), [backend/cmd/ts3streambridge-backend/main.go](../../backend/cmd/ts3streambridge-backend/main.go#L202), [backend/cmd/ts3streambridge-backend/main.go](../../backend/cmd/ts3streambridge-backend/main.go#L213): `os.Exit(1)` in `runPluginMode` bypasses `main()`'s deferred shutdown (`uiSrv.Close`, `mgr.Close`, `closeLog`).
    - [capture/src/main.cpp](../../capture/src/main.cpp#L227-L232), [capture/src/main.cpp](../../capture/src/main.cpp#L297-L305), [capture/src/main.cpp](../../capture/src/main.cpp#L327): Telemetry and `frameInterval` use unclamped CLI parameters rather than the encoder's clamped even dimensions/FPS, and `audio.start()` errors are discarded.
    - [capture/src/audio_capture.cpp](../../capture/src/audio_capture.cpp#L160): `CoUninitialize()` is called unconditionally even if `CoInitializeEx` fails.
    - [plugin/src/plugin_main.cpp](../../plugin/src/plugin_main.cpp#L461): `requestInfoUpdate` only refreshes `PLUGIN_SERVER`, leaving currently selected client/channel info panes stale until re-selected.
