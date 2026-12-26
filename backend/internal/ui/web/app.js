(() => {
  "use strict";

  const params = new URLSearchParams(window.location.search);
  const token = params.get("token") || "";
  const initialMode = params.get("mode") || "";
  const initialStreamId = params.get("stream_id") || "";

  const state = {
    ws: null,
    wsConnected: false,
    reconnectTimer: null,
    backendState: null,
    settings: null,
    publishStatus: null,
    iceServers: [{ urls: ["stun:stun.l.google.com:19302", "stun:stun1.l.google.com:19302"] }],
    serverConnected: false,

    // Active WebRTC viewer session
    pc: null,
    watchingStreamId: "",
    watchingStream: null,
    remoteDescSet: false,
    pendingRemoteCandidates: [],
    answerSent: false,
    pendingLocalCandidates: [],

    // Share / Advanced local preferences
    shareSourceKind: "screen",
    bitrateKbps: 6000,
    hwEncode: true,
    showStats: false,

    // Runtime UI state
    statsTimer: null,
    prevVideoBytes: 0,
    prevAudioBytes: 0,
    prevStatsTs: 0,
    hideControlsTimer: null,
    initialHandled: false,
    settingsDirty: false,
  };

  let detectedSources = { monitors: [], windows: [], hw_encoder_available: false, hw_encoder_name: "" };

  const $ = (id) => document.getElementById(id);

  const el = {
    viewMain: $("viewMain"),
    viewViewer: $("viewViewer"),
    statusDot: $("statusDot"),
    statusText: $("statusText"),
    btnRefresh: $("btnRefresh"),
    btnAdvanced: $("btnAdvanced"),
    errorBanner: $("errorBanner"),
    btnOpenShare: $("btnOpenShare"),
    btnStopPublish: $("btnStopPublish"),
    liveChip: $("liveChip"),
    liveChipText: $("liveChipText"),
    streamCount: $("streamCount"),
    streamsList: $("streamsList"),
    streamsEmpty: $("streamsEmpty"),
    streamsEmptyText: $("streamsEmptyText"),

    viewerStage: $("viewerStage"),
    remoteVideo: $("remoteVideo"),
    viewerPlaceholder: $("viewerPlaceholder"),
    viewerSpinner: $("viewerSpinner"),
    viewerPlaceholderText: $("viewerPlaceholderText"),
    autoplayPrompt: $("autoplayPrompt"),
    btnAutoplayUnmute: $("btnAutoplayUnmute"),
    viewerStreamTitle: $("viewerStreamTitle"),
    btnMute: $("btnMute"),
    volumeSlider: $("volumeSlider"),
    btnFullscreen: $("btnFullscreen"),
    btnCloseViewer: $("btnCloseViewer"),

    statsHud: $("statsHud"),
    statRes: $("statRes"),
    statFps: $("statFps"),
    statCodec: $("statCodec"),
    statBitrate: $("statBitrate"),
    statRtt: $("statRtt"),

    shareModal: $("shareModal"),
    btnCloseShareModal: $("btnCloseShareModal"),
    btnCancelShare: $("btnCancelShare"),
    segMonitor: $("segMonitor"),
    segWindow: $("segWindow"),
    sourceSelectLabel: $("sourceSelectLabel"),
    pubSourceTarget: $("pubSourceTarget"),
    pubAudioMode: $("pubAudioMode"),
    pubRes: $("pubRes"),
    pubFps: $("pubFps"),
    btnStartPublish: $("btnStartPublish"),

    advancedModal: $("advancedModal"),
    btnCloseAdvancedModal: $("btnCloseAdvancedModal"),
    btnCancelAdvanced: $("btnCancelAdvanced"),
    advancedForm: $("advancedForm"),
    advBitrate: $("advBitrate"),
    advHwEncode: $("advHwEncode"),
    advEncoderTag: $("advEncoderTag"),
    advShowStats: $("advShowStats"),
    cfgConnectionMode: $("cfgConnectionMode"),
    cfgBorderless: $("cfgBorderless"),
    cfgAutoFollow: $("cfgAutoFollow"),
    cfgAutoAccept: $("cfgAutoAccept"),
    cfgLocalNotifications: $("cfgLocalNotifications"),
    cfgNicknameSuffix: $("cfgNicknameSuffix"),
    cfgStunServers: $("cfgStunServers"),
    turnList: $("turnList"),
    btnAddTurn: $("btnAddTurn"),

    toastStack: $("toastStack"),
  };

  // ---- Modals & Views --------------------------------------------------------

  function showMainView() {
    el.viewViewer.classList.add("hidden");
    el.viewMain.classList.remove("hidden");
    if (document.fullscreenElement) {
      document.exitFullscreen().catch(() => {});
    }
    notifyHostFullscreen(false);
  }

  function showViewerView() {
    closeModals();
    el.viewMain.classList.add("hidden");
    el.viewViewer.classList.remove("hidden");
    el.statsHud.classList.toggle("hidden", !state.showStats);
    bumpControlsVisibility();
  }

  function openShareModal() {
    el.advancedModal.classList.add("hidden");
    el.shareModal.classList.remove("hidden");
    setShareSourceKind(state.shareSourceKind);
    sendWS({ type: "list_sources" });
  }

  function openAdvancedModal() {
    el.shareModal.classList.add("hidden");
    el.advancedModal.classList.remove("hidden");
    state.settingsDirty = false;
    if (state.settings) {
      populateAdvancedForm(state.settings);
    }
    el.advBitrate.value = String(state.bitrateKbps);
    el.advHwEncode.checked = state.hwEncode;
    el.advShowStats.checked = state.showStats;
    if (!detectedSources.hw_encoder_name) {
      sendWS({ type: "list_sources" });
    }
  }

  function closeModals() {
    el.shareModal.classList.add("hidden");
    el.advancedModal.classList.add("hidden");
    state.settingsDirty = false;
    if (state.settings) {
      populateAdvancedForm(state.settings);
    }
  }

  function setShareSourceKind(kind) {
    state.shareSourceKind = kind === "window" ? "window" : "screen";
    el.segMonitor.classList.toggle("active", state.shareSourceKind === "screen");
    el.segWindow.classList.toggle("active", state.shareSourceKind === "window");
    el.sourceSelectLabel.textContent = state.shareSourceKind === "window" ? "Window" : "Monitor";

    // Per-app process loopback requires a target window PID; disable it when capturing a monitor.
    const appOpt = el.pubAudioMode.querySelector('option[value="app"]');
    if (appOpt) {
      appOpt.disabled = state.shareSourceKind === "screen";
      if (state.shareSourceKind === "screen" && el.pubAudioMode.value === "app") {
        el.pubAudioMode.value = "system";
      }
    }
    renderSourceTargets();
  }

  function renderSourceTargets() {
    el.pubSourceTarget.innerHTML = "";
    if (state.shareSourceKind === "window") {
      const wins = detectedSources.windows || [];
      if (wins.length === 0) {
        const opt = document.createElement("option");
        opt.value = "";
        opt.textContent = "No windows detected";
        el.pubSourceTarget.appendChild(opt);
        return;
      }
      for (const w of wins) {
        const opt = document.createElement("option");
        opt.value = w.id;
        opt.dataset.pid = String(w.pid || 0);
        const proc = w.process ? ` — ${w.process}` : "";
        opt.textContent = `${w.title}${proc}`;
        el.pubSourceTarget.appendChild(opt);
      }
      return;
    }

    const mons = detectedSources.monitors || [];
    if (mons.length === 0) {
      const opt = document.createElement("option");
      opt.value = "monitor:0";
      opt.textContent = "Primary Display";
      el.pubSourceTarget.appendChild(opt);
      return;
    }
    for (const m of mons) {
      const opt = document.createElement("option");
      opt.value = m.id;
      opt.textContent = m.name;
      if (m.primary) opt.selected = true;
      el.pubSourceTarget.appendChild(opt);
    }
  }

  function showToast(level, message) {
    if (!message) return;
    const node = document.createElement("div");
    node.className = "toast " + (level || "info");
    node.textContent = message;
    el.toastStack.appendChild(node);
    setTimeout(() => node.remove(), 4200);
  }

  function notifyHostFullscreen(isFs) {
    if (window.chrome && window.chrome.webview) {
      try {
        window.chrome.webview.postMessage({ type: "set_fullscreen", fullscreen: Boolean(isFs) });
      } catch {
        // browser mode
      }
    }
  }

  // ---- WebSocket Bridge ------------------------------------------------------

  function sendWS(obj) {
    if (state.ws && state.ws.readyState === WebSocket.OPEN) {
      state.ws.send(JSON.stringify(obj));
      return true;
    }
    return false;
  }

  function connectWS() {
    if (state.reconnectTimer) {
      clearTimeout(state.reconnectTimer);
      state.reconnectTimer = null;
    }
    const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
    const discoverFlag = initialStreamId ? "&discover=0" : "";
    const wsUrl = `${proto}//${window.location.host}/ws?token=${encodeURIComponent(token)}${discoverFlag}`;
    const ws = new WebSocket(wsUrl);
    state.ws = ws;

    ws.onopen = () => {
      state.wsConnected = true;
      sendWS({ type: "get_state" });
    };

    ws.onclose = () => {
      state.wsConnected = false;
      renderStatus();
      state.reconnectTimer = setTimeout(connectWS, 1500);
    };

    ws.onerror = () => {};

    ws.onmessage = (ev) => {
      let msg;
      try {
        msg = JSON.parse(ev.data);
      } catch {
        return;
      }
      handleBackendMessage(msg);
    };
  }

  function handleBackendMessage(msg) {
    switch (msg.type) {
      case "state":
        state.backendState = msg.state || null;
        state.settings = msg.settings || state.settings;
        if (msg.publish_status) {
          state.publishStatus = msg.publish_status;
        }
        if (Array.isArray(msg.ice_servers)) {
          state.iceServers = msg.ice_servers;
        }
        state.serverConnected = Boolean(msg.server_connected);
        if (!state.settingsDirty && state.settings) {
          populateAdvancedForm(state.settings);
        }
        renderAll();
        if (!state.initialHandled) {
          state.initialHandled = true;
          applyInitialRoute();
        }
        break;

      case "watch_offer":
        handleWatchOffer(msg).catch((err) => {
          if (state.watchingStreamId !== msg.stream_id) {
            return;
          }
          console.error("handleWatchOffer failed:", err);
          showToast("error", "WebRTC connection error: " + err.message);
          teardownPeerConnection();
          showMainView();
        });
        break;

      case "watch_candidate":
        handleRemoteCandidate(msg);
        break;

      case "watch_closed":
        if (msg.stream_id === state.watchingStreamId) {
          showToast("info", "Stream ended");
          teardownPeerConnection();
          showMainView();
        }
        break;

      case "watch_error":
        showToast("error", msg.error || "Unable to open stream");
        if (!msg.stream_id || msg.stream_id === state.watchingStreamId) {
          teardownPeerConnection();
          showMainView();
        }
        break;

      case "command":
        handleCommand(msg.action, msg.stream_id || "");
        break;

      case "toast":
        showToast(msg.level || "info", msg.message || "");
        break;

      case "sources":
        if (msg.ready && msg.sources) {
          detectedSources = msg.sources;
          renderSourceTargets();
          el.advEncoderTag.textContent = detectedSources.hw_encoder_available
            ? (detectedSources.hw_encoder_name || "NVENC")
            : "Software H.264";
        }
        break;

      case "publish_status":
        state.publishStatus = msg.status || null;
        if (state.publishStatus && state.publishStatus.active) {
          el.shareModal.classList.add("hidden");
        }
        renderAll();
        break;
    }
  }

  function applyInitialRoute() {
    if (initialStreamId) {
      startWatch(initialStreamId);
      return;
    }
    switch (initialMode) {
      case "watch":
        showViewerView();
        break;
      case "start":
      case "start_stream":
        showMainView();
        openShareModal();
        break;
      case "settings":
        showMainView();
        openAdvancedModal();
        break;
      default:
        showMainView();
        break;
    }
  }

  function handleCommand(action, streamId) {
    if (window.chrome && window.chrome.webview) {
      try {
        window.chrome.webview.postMessage({ type: "focus_window" });
      } catch {
        // ignore
      }
    }
    switch (action) {
      case "watch":
        if (streamId) startWatch(streamId);
        break;
      case "start_stream":
        showMainView();
        openShareModal();
        break;
      case "settings":
        showMainView();
        openAdvancedModal();
        break;
      case "open_panel":
      default:
        if (!state.watchingStreamId) {
          closeModals();
          showMainView();
        }
        break;
    }
  }

  // ---- Main Panel Rendering --------------------------------------------------

  function renderAll() {
    renderStatus();
    renderPublishControls();
    renderStreamsList();
  }

  function renderStatus() {
    const st = state.backendState;
    const isPublishing = Boolean((state.publishStatus && state.publishStatus.active) || (st && st.publishing_stream_id));

    el.statusDot.className = "status-dot";
    if (!state.wsConnected) {
      el.statusText.textContent = "Connecting…";
      return;
    }
    if (!state.serverConnected) {
      el.statusText.textContent = "Disconnected";
      return;
    }
    if (st && !st.stream_p2p) {
      el.statusDot.classList.add("warn");
      el.statusText.textContent = "No TS6 support";
      return;
    }
    if (st && st.error_kind === "server_full") {
      el.statusDot.classList.add("error");
      el.statusText.textContent = "Server full";
      return;
    }
    if (isPublishing) {
      el.statusDot.classList.add("live");
      el.statusText.textContent = "Live";
      return;
    }
    if (state.watchingStreamId) {
      el.statusDot.classList.add("ready");
      el.statusText.textContent = "Watching";
      return;
    }
    if (st && st.companion_connected) {
      el.statusDot.classList.add("ready");
      el.statusText.textContent = "Ready";
      return;
    }
    el.statusText.textContent = "Standby";
  }

  function renderPublishControls() {
    const st = state.backendState;
    const pub = state.publishStatus;
    const isPublishing = Boolean((pub && pub.active) || (st && st.publishing_stream_id));

    el.btnStopPublish.classList.toggle("hidden", !isPublishing);
    el.liveChip.classList.toggle("hidden", !isPublishing);
    if (isPublishing) {
      const viewers = pub && typeof pub.viewer_count === "number" ? pub.viewer_count : 0;
      el.liveChipText.textContent = viewers === 1 ? "Live · 1 viewer" : `Live · ${viewers} viewers`;
    }

    if (st && st.error) {
      el.errorBanner.textContent = st.error;
      el.errorBanner.classList.remove("hidden");
    } else {
      el.errorBanner.classList.add("hidden");
    }
  }

  function renderStreamsList() {
    const st = state.backendState;
    const rawStreams = st && Array.isArray(st.active_streams) ? st.active_streams : [];
    const streams = rawStreams.filter((s) => !s.is_self);

    el.streamCount.textContent = String(streams.length);
    el.streamsList.innerHTML = "";

    if (streams.length === 0) {
      el.streamsEmpty.classList.remove("hidden");
      if (!state.serverConnected) {
        el.streamsEmptyText.textContent = "Connect to a TeamSpeak 6 server.";
      } else if (st && !st.stream_p2p) {
        el.streamsEmptyText.textContent = "This server does not support TeamSpeak 6 streaming.";
      } else {
        el.streamsEmptyText.textContent = "No active streams right now.";
      }
      return;
    }

    el.streamsEmpty.classList.add("hidden");
    for (const s of streams) {
      const row = document.createElement("div");
      row.className = "stream-row";

      const info = document.createElement("div");
      info.className = "stream-info";

      const owner = document.createElement("div");
      owner.className = "stream-owner";
      owner.textContent = s.owner_nick || `User #${s.clid}`;

      const sub = document.createElement("div");
      sub.className = "stream-sub";
      const title = s.name || "Screen Share";
      sub.textContent = s.audio ? `${title} · 🔊` : title;

      info.appendChild(owner);
      info.appendChild(sub);

      const btn = document.createElement("button");
      const isWatching = s.id === state.watchingStreamId;
      btn.className = "btn btn-primary btn-sm";
      btn.textContent = isWatching ? "Open Viewer" : "Watch Stream";
      btn.addEventListener("click", () => {
        if (isWatching) {
          showViewerView();
        } else {
          startWatch(s.id, s);
        }
      });

      row.appendChild(info);
      row.appendChild(btn);
      el.streamsList.appendChild(row);
    }
  }

  // ---- WebRTC Viewer (Preserves Proven TS6 -> TS3 Signaling Order) -----------

  function startWatch(streamId, streamMeta) {
    if (!streamId) return;
    if (state.watchingStreamId && state.watchingStreamId !== streamId) {
      leaveCurrentWatch();
    }
    teardownPeerConnection(true);
    state.watchingStreamId = streamId;
    state.watchingStream = streamMeta || null;
    updateViewerTitle();
    showViewerView();
    el.viewerPlaceholder.classList.remove("hidden");
    el.viewerSpinner.classList.remove("hidden");
    el.viewerPlaceholderText.textContent = "Connecting to stream…";
    renderStatus();

    sendWS({ type: "watch", stream_id: streamId, message: "" });
  }

  async function handleWatchOffer(msg) {
    const streamId = msg.stream_id;
    const offerSDP = msg.sdp;
    if (!streamId || !offerSDP) {
      throw new Error("Empty SDP offer");
    }
    if (state.watchingStreamId && state.watchingStreamId !== streamId) {
      return;
    }

    teardownPeerConnection(true);
    state.watchingStreamId = streamId;
    state.watchingStream = msg.stream || state.watchingStream || { id: streamId };
    state.remoteDescSet = false;
    state.pendingRemoteCandidates = [];
    state.answerSent = false;
    state.pendingLocalCandidates = [];

    updateViewerTitle();
    showViewerView();

    const pc = new RTCPeerConnection({
      iceServers: state.iceServers,
      bundlePolicy: "max-bundle",
    });
    state.pc = pc;

    const remoteStream = new MediaStream();
    el.remoteVideo.srcObject = remoteStream;

    pc.ontrack = (event) => {
      if (state.pc !== pc) return;
      if (event.receiver && "playoutDelayHint" in event.receiver) {
        try {
          event.receiver.playoutDelayHint = 0;
        } catch {
          // unsupported
        }
      }
      if (event.streams && event.streams[0]) {
        el.remoteVideo.srcObject = event.streams[0];
      } else {
        remoteStream.addTrack(event.track);
      }
      el.viewerPlaceholder.classList.add("hidden");
      tryStartPlayback();
    };

    // Strict TS6 ordering: buffer local candidates until watch_answer is sent.
    pc.onicecandidate = (event) => {
      if (state.pc !== pc) return;
      if (!event.candidate || !event.candidate.candidate) return;
      const payload = {
        type: "watch_candidate",
        stream_id: streamId,
        candidate: event.candidate.candidate,
        sdp_mid: event.candidate.sdpMid ?? undefined,
        sdp_mline_index: event.candidate.sdpMLineIndex ?? undefined,
      };
      if (!state.answerSent) {
        state.pendingLocalCandidates.push(payload);
      } else {
        sendWS(payload);
      }
    };

    pc.onconnectionstatechange = () => {
      if (state.pc !== pc) return;
      if (pc.connectionState === "failed") {
        showToast("error", "P2P connection failed. Check your STUN/TURN settings.");
      }
    };

    await pc.setRemoteDescription({ type: "offer", sdp: offerSDP });
    if (state.pc !== pc) return;
    state.remoteDescSet = true;

    while (state.pendingRemoteCandidates.length > 0) {
      if (state.pc !== pc) return;
      const c = state.pendingRemoteCandidates.shift();
      try {
        await pc.addIceCandidate(c);
      } catch (err) {
        console.warn("addIceCandidate buffered error:", err);
      }
    }

    const answer = await pc.createAnswer();
    if (state.pc !== pc) return;
    await pc.setLocalDescription(answer);
    if (state.pc !== pc) return;

    sendWS({
      type: "watch_answer",
      stream_id: streamId,
      sdp: answer.sdp,
    });
    state.answerSent = true;

    while (state.pendingLocalCandidates.length > 0) {
      sendWS(state.pendingLocalCandidates.shift());
    }

    startStatsLoop();
    bumpControlsVisibility();
    renderStatus();
  }

  function handleRemoteCandidate(msg) {
    if (!msg.stream_id || msg.stream_id !== state.watchingStreamId || !msg.candidate) return;
    const init = {
      candidate: msg.candidate,
      sdpMid: msg.sdp_mid ?? null,
      sdpMLineIndex: msg.sdp_mline_index ?? null,
    };
    if (!state.pc || !state.remoteDescSet) {
      state.pendingRemoteCandidates.push(init);
      return;
    }
    state.pc.addIceCandidate(init).catch((err) => console.warn("addIceCandidate error:", err));
  }

  function leaveCurrentWatch() {
    const id = state.watchingStreamId;
    if (id) {
      sendWS({ type: "watch_leave", stream_id: id });
    }
    teardownPeerConnection(false);
    showMainView();
    renderAll();
  }

  function teardownPeerConnection(keepConnecting = false) {
    stopStatsLoop();
    if (state.pc) {
      try {
        state.pc.ontrack = null;
        state.pc.onicecandidate = null;
        state.pc.onconnectionstatechange = null;
        state.pc.close();
      } catch {
        // ignore
      }
      state.pc = null;
    }
    el.remoteVideo.srcObject = null;
    el.autoplayPrompt.classList.add("hidden");
    state.remoteDescSet = false;
    state.pendingRemoteCandidates = [];
    state.answerSent = false;
    state.pendingLocalCandidates = [];

    if (!keepConnecting) {
      state.watchingStreamId = "";
      state.watchingStream = null;
    }
  }

  function updateViewerTitle() {
    const s = state.watchingStream;
    if (!s) {
      el.viewerStreamTitle.textContent = "Stream";
      return;
    }
    el.viewerStreamTitle.textContent = s.owner_nick
      ? `${s.owner_nick} — ${s.name || "Stream"}`
      : (s.name || "Stream");
  }

  async function tryStartPlayback() {
    try {
      await el.remoteVideo.play();
      el.autoplayPrompt.classList.add("hidden");
    } catch {
      el.remoteVideo.muted = true;
      updateMuteUI();
      try {
        await el.remoteVideo.play();
      } catch {
        // user click required
      }
      el.autoplayPrompt.classList.remove("hidden");
    }
  }

  function updateMuteUI() {
    const muted = el.remoteVideo.muted || el.remoteVideo.volume === 0;
    el.btnMute.textContent = muted ? "🔇" : "🔊";
    el.volumeSlider.value = muted ? "0" : String(el.remoteVideo.volume);
  }

  function bumpControlsVisibility() {
    el.viewerStage.classList.remove("controls-hidden");
    if (state.hideControlsTimer) {
      clearTimeout(state.hideControlsTimer);
    }
    if (state.watchingStreamId) {
      state.hideControlsTimer = setTimeout(() => {
        el.viewerStage.classList.add("controls-hidden");
      }, 2400);
    }
  }

  // ---- Optional Stats HUD ----------------------------------------------------

  function startStatsLoop() {
    stopStatsLoop();
    state.prevVideoBytes = 0;
    state.prevAudioBytes = 0;
    state.prevStatsTs = 0;
    state.statsTimer = setInterval(pollStats, 1000);
  }

  function stopStatsLoop() {
    if (state.statsTimer) {
      clearInterval(state.statsTimer);
      state.statsTimer = null;
    }
  }

  async function pollStats() {
    if (!state.pc || !state.showStats) return;
    try {
      const report = await state.pc.getStats();
      const codecs = new Map();
      let videoRtp = null;
      let audioRtp = null;
      let pair = null;

      report.forEach((stat) => {
        if (stat.type === "codec") codecs.set(stat.id, stat);
        else if (stat.type === "inbound-rtp" && stat.kind === "video") videoRtp = stat;
        else if (stat.type === "inbound-rtp" && stat.kind === "audio") audioRtp = stat;
        else if (stat.type === "candidate-pair" && (stat.nominated || stat.state === "succeeded")) {
          if (!pair || stat.nominated) pair = stat;
        }
      });

      const now = performance.now();
      const vBytes = videoRtp ? (videoRtp.bytesReceived || 0) : 0;
      const aBytes = audioRtp ? (audioRtp.bytesReceived || 0) : 0;
      let kbps = 0;
      if (state.prevStatsTs > 0 && now > state.prevStatsTs) {
        const dt = (now - state.prevStatsTs) / 1000;
        kbps = Math.round((Math.max(0, (vBytes - state.prevVideoBytes) + (aBytes - state.prevAudioBytes)) * 8) / dt / 1000);
      }
      state.prevVideoBytes = vBytes;
      state.prevAudioBytes = aBytes;
      state.prevStatsTs = now;

      if (videoRtp) {
        const w = videoRtp.frameWidth || el.remoteVideo.videoWidth || 0;
        const h = videoRtp.frameHeight || el.remoteVideo.videoHeight || 0;
        el.statRes.textContent = w && h ? `${w}×${h}` : "—";
        el.statFps.textContent = videoRtp.framesPerSecond != null ? `${Math.round(videoRtp.framesPerSecond)}` : "—";
        const vc = codecs.get(videoRtp.codecId);
        el.statCodec.textContent = vc ? (vc.mimeType || "").replace(/^video\//i, "") : "—";
      }
      el.statBitrate.textContent = kbps > 0 ? `${kbps} kbps` : "—";
      el.statRtt.textContent = pair && pair.currentRoundTripTime != null
        ? `${Math.round(pair.currentRoundTripTime * 1000)} ms`
        : "—";
    } catch {
      // ignore
    }
  }

  // ---- Advanced Settings Form ------------------------------------------------

  function addTurnRow(entry = { urls: [""], username: "", credential: "" }) {
    const row = document.createElement("div");
    row.className = "turn-row";
    row.innerHTML = `
      <input type="text" class="turn-url" placeholder="turn:host:3478" />
      <input type="text" class="turn-user" placeholder="Username" />
      <input type="password" class="turn-cred" placeholder="Password" />
      <button type="button" class="btn btn-sm btn-danger turn-del">✕</button>
    `;
    row.querySelector(".turn-url").value = Array.isArray(entry.urls) ? (entry.urls[0] || "") : "";
    row.querySelector(".turn-user").value = entry.username || "";
    row.querySelector(".turn-cred").value = entry.credential || "";
    row.querySelector(".turn-del").addEventListener("click", () => {
      state.settingsDirty = true;
      row.remove();
    });
    el.turnList.appendChild(row);
  }

  function populateAdvancedForm(cfg) {
    el.cfgConnectionMode.value = cfg.connection_mode || "on_demand";
    el.cfgBorderless.checked = cfg.borderless_capture !== false;
    el.cfgAutoFollow.checked = Boolean(cfg.auto_follow_channel);
    el.cfgAutoAccept.checked = Boolean(cfg.auto_accept_viewers);
    el.cfgLocalNotifications.checked = cfg.local_stream_notifications !== false;
    el.cfgNicknameSuffix.value = cfg.nickname_suffix || " [Stream]";
    el.cfgStunServers.value = (cfg.stun_servers || []).join("\n");
    el.turnList.innerHTML = "";
    for (const t of (cfg.turn_servers || [])) {
      addTurnRow(t);
    }
  }

  function toggleFullscreen() {
    if (document.fullscreenElement) {
      document.exitFullscreen().catch(() => {});
      notifyHostFullscreen(false);
    } else {
      el.viewerStage.requestFullscreen().catch(() => {});
      notifyHostFullscreen(true);
    }
  }

  // ---- Event Wiring ----------------------------------------------------------

  el.btnRefresh.addEventListener("click", () => {
    sendWS({ type: "refresh_streams" });
  });

  el.btnAdvanced.addEventListener("click", () => openAdvancedModal());
  el.btnOpenShare.addEventListener("click", () => openShareModal());
  el.btnStopPublish.addEventListener("click", () => sendWS({ type: "stop_publish" }));

  el.btnCloseShareModal.addEventListener("click", () => closeModals());
  el.btnCancelShare.addEventListener("click", () => closeModals());
  el.segMonitor.addEventListener("click", () => setShareSourceKind("screen"));
  el.segWindow.addEventListener("click", () => setShareSourceKind("window"));

  el.btnStartPublish.addEventListener("click", () => {
    const [wStr, hStr] = (el.pubRes.value || "1920x1080").split("x");
    const width = parseInt(wStr, 10) || 1920;
    const height = parseInt(hStr, 10) || 1080;
    const fps = parseInt(el.pubFps.value, 10) || 60;
    const selectedOpt = el.pubSourceTarget.options[el.pubSourceTarget.selectedIndex];
    const rawSourceId = el.pubSourceTarget.value || "";
    if (state.shareSourceKind === "window" && !rawSourceId) {
      showToast("warn", "Select a valid window before starting the stream.");
      return;
    }
    const sourceId = rawSourceId || "monitor:0";
    const audioPid = selectedOpt && selectedOpt.dataset.pid ? parseInt(selectedOpt.dataset.pid, 10) : 0;
    const label = selectedOpt ? selectedOpt.textContent.trim() : "Screen Share";
    let audioMode = el.pubAudioMode.value || "system";
    if (state.shareSourceKind === "screen" && audioMode === "app") {
      audioMode = "system";
    }
    const borderless = state.settings ? state.settings.borderless_capture !== false : true;

    sendWS({
      type: "start_publish",
      name: label.slice(0, 64) || "Screen Share",
      source: state.shareSourceKind,
      source_id: sourceId,
      audio_mode: audioMode,
      audio_pid: audioPid || 0,
      width,
      height,
      fps,
      bitrate_kbps: state.bitrateKbps,
      hw_encode: state.hwEncode,
      borderless,
    });
    el.shareModal.classList.add("hidden");
  });

  el.btnCloseAdvancedModal.addEventListener("click", () => closeModals());
  el.btnCancelAdvanced.addEventListener("click", () => closeModals());
  el.btnAddTurn.addEventListener("click", () => {
    state.settingsDirty = true;
    addTurnRow();
  });

  el.advancedForm.addEventListener("input", () => {
    state.settingsDirty = true;
  });

  el.advancedForm.addEventListener("submit", (e) => {
    e.preventDefault();
    const bitrate = Math.max(500, Math.min(25000, parseInt(el.advBitrate.value, 10) || 6000));
    state.bitrateKbps = bitrate;
    state.hwEncode = el.advHwEncode.checked;
    state.showStats = el.advShowStats.checked;
    el.statsHud.classList.toggle("hidden", !state.showStats);

    if (state.publishStatus && state.publishStatus.active) {
      sendWS({ type: "set_bitrate", bitrate_kbps: bitrate });
    }

    const stuns = el.cfgStunServers.value
      .split(/\r?\n/)
      .map((s) => s.trim())
      .filter(Boolean);

    const turns = [];
    el.turnList.querySelectorAll(".turn-row").forEach((row) => {
      const url = row.querySelector(".turn-url").value.trim();
      if (!url) return;
      turns.push({
        urls: [url],
        username: row.querySelector(".turn-user").value.trim(),
        credential: row.querySelector(".turn-cred").value,
      });
    });

    const payload = {
      config_version: 2,
      connection_mode: el.cfgConnectionMode.value,
      borderless_capture: el.cfgBorderless.checked,
      auto_follow_channel: el.cfgAutoFollow.checked,
      auto_accept_viewers: el.cfgAutoAccept.checked,
      local_stream_notifications: el.cfgLocalNotifications.checked,
      nickname_suffix: el.cfgNicknameSuffix.value,
      stun_servers: stuns,
      turn_servers: turns,
    };

    state.settingsDirty = false;
    sendWS({ type: "update_settings", settings: payload });
    closeModals();
  });

  // Viewer controls
  el.btnAutoplayUnmute.addEventListener("click", () => {
    el.remoteVideo.muted = false;
    el.remoteVideo.volume = Math.max(0.2, parseFloat(el.volumeSlider.value) || 1);
    updateMuteUI();
    tryStartPlayback();
  });

  el.btnMute.addEventListener("click", () => {
    el.remoteVideo.muted = !el.remoteVideo.muted;
    updateMuteUI();
  });

  el.volumeSlider.addEventListener("input", () => {
    const v = parseFloat(el.volumeSlider.value);
    el.remoteVideo.volume = v;
    el.remoteVideo.muted = v === 0;
    updateMuteUI();
  });

  el.btnFullscreen.addEventListener("click", toggleFullscreen);
  el.btnCloseViewer.addEventListener("click", leaveCurrentWatch);

  el.viewerStage.addEventListener("mousemove", bumpControlsVisibility);
  el.viewerStage.addEventListener("click", bumpControlsVisibility);
  el.remoteVideo.addEventListener("dblclick", toggleFullscreen);

  document.addEventListener("fullscreenchange", () => {
    notifyHostFullscreen(Boolean(document.fullscreenElement));
  });

  document.addEventListener("keydown", (e) => {
    if (e.target && /^(INPUT|TEXTAREA|SELECT)$/.test(e.target.tagName)) return;
    if (e.key === "Escape") {
      if (!el.shareModal.classList.contains("hidden") || !el.advancedModal.classList.contains("hidden")) {
        closeModals();
        return;
      }
      if (state.watchingStreamId && !document.fullscreenElement) {
        leaveCurrentWatch();
      }
      return;
    }
    if (!state.watchingStreamId) return;
    if (e.key === "f" || e.key === "F") {
      toggleFullscreen();
    } else if (e.key === "m" || e.key === "M") {
      el.remoteVideo.muted = !el.remoteVideo.muted;
      updateMuteUI();
    } else if (e.key === "i" || e.key === "I") {
      state.showStats = !state.showStats;
      el.statsHud.classList.toggle("hidden", !state.showStats);
    }
  });

  // Backdrop click closes modals
  [el.shareModal, el.advancedModal].forEach((modal) => {
    modal.addEventListener("click", (e) => {
      if (e.target === modal) closeModals();
    });
  });

  window.addEventListener("pagehide", () => {
    if (state.watchingStreamId) {
      sendWS({ type: "watch_leave", stream_id: state.watchingStreamId });
    }
  });

  connectWS();
})();
