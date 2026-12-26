/*
 * TS3StreamBridge — TeamSpeak 3 Plugin (API 26, Windows x64, zero Qt)
 * Adds native TeamSpeak 6 STREAM_P2P support to TeamSpeak 3 via companion backend.
 */

#include <Windows.h>

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "plugin_definitions.h"
#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_errors_rare.h"
#include "teamspeak/public_rare_definitions.h"
#include "ts3_functions.h"

#include "backend_process.h"
#include "json_util.h"
#include "path_util.h"
#include "peer_protocol.h"
#include "pipe_server.h"

#include <unordered_set>

#define PLUGIN_API_VERSION 26
#define PLUGIN_NAME        "TS3StreamBridge"
#define PLUGIN_VERSION     "0.2.0-alpha.2"
#define PLUGIN_AUTHOR      "TS3StreamBridge Contributors"
#define PLUGIN_DESCRIPTION "Native TeamSpeak 6 streaming (STREAM_P2P / WebRTC) bridge for TeamSpeak 3."
#define PLUGINS_EXPORTDLL  __declspec(dllexport)

namespace {

constexpr size_t kPathBufSize = 1024;
constexpr size_t kServerBufSize = 512;
constexpr size_t kChannelBufSize = 1024;

enum MenuId {
    MENU_CLIENT_WATCH = 1,
    MENU_CHANNEL_OPEN_PANEL = 10,
    MENU_CHANNEL_START_STREAM = 11,
    MENU_CHANNEL_STOP_STREAM = 12,
    MENU_GLOBAL_OPEN_PANEL = 20,
    MENU_GLOBAL_START_STREAM = 21,
    MENU_GLOBAL_STOP_STREAM = 22,
    MENU_GLOBAL_REFRESH = 23,
    MENU_GLOBAL_SETTINGS = 24,
};

struct ActiveStreamInfo {
    std::string id;
    uint64_t clid = 0;
    std::string ownerUid;
    std::string ownerNick;
    uint64_t realClid = 0;
    std::string realUid;
    std::string realNick;
    uint64_t channelId = 0;
    std::string name;
    std::string source;
    bool audio = false;
    uint64_t viewers = 0;
    bool watching = false;
    bool isSelf = false;
    bool viaPeer = false;
};

struct PeerStreamRecord {
    uint64_t handlerId = 0;
    std::string streamId;
    uint64_t realClid = 0;
    std::string realUid;
    std::string realNick;
    uint64_t companionClid = 0;
    uint64_t channelId = 0;
    std::string source;
    bool audio = false;
    std::string name;
};

struct LiveNoticeRecord {
    std::string streamId;
    uint64_t realClid = 0;
    uint64_t companionClid = 0;
    uint64_t channelId = 0;
    std::string displayNick;
    std::string name;
    std::string source;
    bool audio = false;
    bool isSelf = false;
    bool fromPeer = false;
};

struct PublishedAnnounceState {
    uint64_t handlerId = 0;
    std::string streamId;
    uint64_t companionClid = 0;
    uint64_t channelId = 0;
    bool audio = false;
    std::string source;
    std::string name;
};

struct BackendStateCache {
    uint64_t handlerId = 0;
    bool companionConnected = false;
    uint64_t companionClid = 0;
    std::string companionNick;
    std::string connectionMode;
    bool localStreamNotifications = true;
    bool streamP2P = false;
    std::string publishingStreamId;
    std::vector<ActiveStreamInfo> activeStreams;
    std::string lastError;
};

struct TS3Functions g_ts3{};
std::mutex g_stateMu;
std::mutex g_lifecycleMu;
std::mutex g_uiQueueMu;
std::string g_pluginId;
std::string g_dllPath;
std::string g_pluginDir;
std::string g_ts3ReportedPluginDir;
std::string g_configDir;
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_processTerminating{false};
std::atomic<uint64_t> g_activeHandlerId{0};
std::atomic<uint64_t> g_lastClientsSnapshotMs{0};
std::atomic<DWORD> g_mainThreadId{0};

constexpr UINT kWmDispatchUi = WM_APP + 42;
HWND g_dispatchHwnd = nullptr;
HINSTANCE g_moduleInst = nullptr;
std::wstring g_dispatchClassName;
bool g_dispatchPosted = false;
bool g_infoUpdatePending = false;
uint64_t g_infoUpdateHandler = 0;
bool g_clientsSnapshotPending = false;
uint64_t g_clientsSnapshotHandler = 0;
std::deque<std::function<void()>> g_uiQueue;

std::unique_ptr<ts3sb::PipeServer> g_pipe;
std::unique_ptr<ts3sb::BackendProcess> g_backend;
BackendStateCache g_cache;
std::unordered_map<std::string, PeerStreamRecord> g_peerStreams;
std::unordered_map<std::string, LiveNoticeRecord> g_knownLiveStreams;
PublishedAnnounceState g_publishedAnnounce;
std::unordered_set<uint64_t> g_syncSentHandlers;
std::unordered_map<uint64_t, uint64_t> g_syncReplyCooldownMs;
uint64_t g_lastSyncReplyGlobalMs = 0;
std::string g_uiUrl;
std::string g_uiToken;

void sendClientsSnapshot(uint64 scHandlerID);
void sendPeerStreamToBackend(const PeerStreamRecord& rec, bool active);
void reconcileLiveStreamsAndNotify(uint64_t handlerId, bool companionJustDisconnected);
void sendPluginCommandOnMainThread(uint64_t scHandlerID, const std::string& payload, int targetMode, anyID targetClientId = 0);

void freeTs3Mem(void* ptr) {
    if (ptr && g_ts3.freeMemory) {
        g_ts3.freeMemory(ptr);
    }
}

void triggerDispatchMessageLocked() {
    if (g_dispatchHwnd && !g_dispatchPosted) {
        g_dispatchPosted = true;
        // PostMessageW is asynchronous/non-blocking; calling inside g_uiQueueMu prevents
        // HWND destroy/recycle races with destroyUiDispatchWindow().
        if (!PostMessageW(g_dispatchHwnd, kWmDispatchUi, 0, 0)) {
            g_dispatchPosted = false;
        }
    }
}

void drainUiDispatchQueue() {
    try {
        std::vector<std::function<void()>> batch;
        bool doInfoUpdate = false;
        uint64_t infoHid = 0;
        bool doClientsSnap = false;
        uint64_t snapHid = 0;
        {
            std::lock_guard<std::mutex> lk(g_uiQueueMu);
            g_dispatchPosted = false;
            while (!g_uiQueue.empty()) {
                batch.push_back(std::move(g_uiQueue.front()));
                g_uiQueue.pop_front();
            }
            if (g_infoUpdatePending) {
                doInfoUpdate = true;
                infoHid = g_infoUpdateHandler;
                g_infoUpdatePending = false;
            }
            if (g_clientsSnapshotPending) {
                doClientsSnap = true;
                snapHid = g_clientsSnapshotHandler;
                g_clientsSnapshotPending = false;
            }
        }
        if (!g_initialized.load() || g_processTerminating.load()) {
            return;
        }
        for (auto& fn : batch) {
            if (!g_initialized.load() || g_processTerminating.load()) break;
            try {
                if (fn) fn();
            } catch (...) {
            }
        }
        if (doClientsSnap && snapHid != 0 && g_initialized.load() && !g_processTerminating.load()) {
            try {
                sendClientsSnapshot(snapHid);
            } catch (...) {
            }
        }
        if (doInfoUpdate && infoHid != 0 && g_initialized.load() && !g_processTerminating.load() &&
            g_ts3.requestInfoUpdate) {
            try {
                bool connected = true;
                if (g_ts3.getConnectionStatus) {
                    int st = STATUS_DISCONNECTED;
                    connected = (g_ts3.getConnectionStatus(infoHid, &st) == ERROR_ok &&
                                 st == STATUS_CONNECTION_ESTABLISHED);
                }
                if (connected) {
                    g_ts3.requestInfoUpdate(infoHid, PLUGIN_SERVER, 0);
                }
            } catch (...) {
            }
        }
    } catch (...) {
    }
}

LRESULT CALLBACK uiDispatchWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kWmDispatchUi) {
        drainUiDispatchQueue();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void destroyUiDispatchWindow() {
    HWND hwnd = nullptr;
    HINSTANCE hInst = nullptr;
    std::wstring clsName;
    {
        std::lock_guard<std::mutex> lk(g_uiQueueMu);
        g_uiQueue.clear();
        g_dispatchPosted = false;
        g_infoUpdatePending = false;
        g_infoUpdateHandler = 0;
        g_clientsSnapshotPending = false;
        g_clientsSnapshotHandler = 0;
        hwnd = g_dispatchHwnd;
        g_dispatchHwnd = nullptr;
        hInst = g_moduleInst;
        clsName = std::move(g_dispatchClassName);
        g_dispatchClassName.clear();
    }
    if (hwnd) {
        DestroyWindow(hwnd);
    }
    if (!clsName.empty()) {
        UnregisterClassW(clsName.c_str(), hInst);
    }
}

void createUiDispatchWindow() {
    destroyUiDispatchWindow();

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&uiDispatchWndProc),
        &hMod
    );
    HINSTANCE hInst = static_cast<HINSTANCE>(hMod);
    std::wstring clsName = L"TS3StreamBridgeUiDispatch_" + std::to_wstring(GetCurrentProcessId()) +
                           L"_" + std::to_wstring(reinterpret_cast<uintptr_t>(&uiDispatchWndProc));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &uiDispatchWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = clsName.c_str();
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return;
    }

    HWND hwnd = CreateWindowExW(
        0, clsName.c_str(), L"", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, hInst, nullptr
    );
    if (!hwnd) {
        UnregisterClassW(clsName.c_str(), hInst);
        return;
    }

    std::lock_guard<std::mutex> lk(g_uiQueueMu);
    g_moduleInst = hInst;
    g_dispatchClassName = std::move(clsName);
    g_dispatchHwnd = hwnd;
    g_dispatchPosted = false;
}

// Marshals any TS3 Qt/ClientUI call onto TS3's main GUI thread via our HWND_MESSAGE window.
// Calling Qt-backed TS3Functions (e.g. requestInfoUpdate, printMessage) off the main GUI thread
// crashes Qt5Gui.dll with 0xC0000005.
void postToMainThread(std::function<void()> fn) {
    if (!fn || !g_initialized.load() || g_processTerminating.load()) {
        return;
    }
    DWORD mainTid = g_mainThreadId.load();
    if (mainTid != 0 && GetCurrentThreadId() == mainTid) {
        try {
            fn();
        } catch (...) {
        }
        return;
    }

    std::lock_guard<std::mutex> lk(g_uiQueueMu);
    if (!g_dispatchHwnd || !g_initialized.load() || g_processTerminating.load()) {
        return;
    }
    if (g_uiQueue.size() >= 128) {
        g_uiQueue.pop_front();
    }
    g_uiQueue.push_back(std::move(fn));
    triggerDispatchMessageLocked();
}

// Coalesced main-thread requestInfoUpdate that never consumes FIFO queue slots or latches stuck.
void scheduleServerInfoUpdate(uint64_t handlerId) {
    if (handlerId == 0 || !g_initialized.load() || g_processTerminating.load()) return;
    std::lock_guard<std::mutex> lk(g_uiQueueMu);
    if (!g_dispatchHwnd || !g_initialized.load() || g_processTerminating.load()) return;
    g_infoUpdateHandler = handlerId;
    g_infoUpdatePending = true;
    triggerDispatchMessageLocked();
}

// Coalesced main-thread clients_snapshot so bursts of >128 subscription events never overflow g_uiQueue.
void scheduleClientsSnapshot(uint64 scHandlerID) {
    if (scHandlerID == 0 || !g_initialized.load() || g_processTerminating.load()) return;
    DWORD mainTid = g_mainThreadId.load();
    if (mainTid != 0 && GetCurrentThreadId() == mainTid) {
        sendClientsSnapshot(scHandlerID);
        return;
    }
    std::lock_guard<std::mutex> lk(g_uiQueueMu);
    if (!g_dispatchHwnd || !g_initialized.load() || g_processTerminating.load()) return;
    g_clientsSnapshotHandler = scHandlerID;
    g_clientsSnapshotPending = true;
    triggerDispatchMessageLocked();
}

void ensureModulePathsLocked() {
    if (g_dllPath.empty()) {
        g_dllPath = ts3sb::getModuleFilePath(reinterpret_cast<const void*>(&ensureModulePathsLocked));
    }
    if (g_pluginDir.empty() && !g_dllPath.empty()) {
        g_pluginDir = ts3sb::parentDirOf(g_dllPath);
    }
}

// Strip BBCode brackets from untrusted remote strings before inserting into TS3 infoData.
std::string sanitizeBBCode(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == '[' || c == ']' || c == '\r' || c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

void sendPipeLineSafe(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_lifecycleMu);
    if (g_initialized.load() && g_pipe) {
        g_pipe->sendLine(line);
    }
}

void logMsg(const std::string& msg, enum LogLevel lvl = LogLevel_INFO, uint64_t scHandler = 0) {
    if (g_ts3.logMessage) {
        g_ts3.logMessage(msg.c_str(), lvl, "TS3StreamBridge", scHandler);
    }
}

bool hasStreamP2PExtension(const std::string& ext) {
    return ext.find("STREAM_P2P") != std::string::npos;
}

std::string buildClientsJsonArray(uint64 scHandlerID) {
    anyID* ids = nullptr;
    if (!g_ts3.getClientList || g_ts3.getClientList(scHandlerID, &ids) != ERROR_ok || !ids) {
        return "[]";
    }

    std::ostringstream oss;
    oss << "[";
    bool first = true;
    for (size_t i = 0; ids[i] != 0; ++i) {
        anyID clid = ids[i];
        char* uid = nullptr;
        char* nick = nullptr;
        uint64 chId = 0;

        if (g_ts3.getClientVariableAsString) {
            g_ts3.getClientVariableAsString(scHandlerID, clid, CLIENT_UNIQUE_IDENTIFIER, &uid);
            g_ts3.getClientVariableAsString(scHandlerID, clid, CLIENT_NICKNAME, &nick);
        }
        if (g_ts3.getChannelOfClient) {
            g_ts3.getChannelOfClient(scHandlerID, clid, &chId);
        }

        if (!first) oss << ",";
        first = false;
        oss << "{"
            << "\"clid\":" << clid << ","
            << "\"uid\":" << ts3sb::jsonQuote(uid ? uid : "") << ","
            << "\"nick\":" << ts3sb::jsonQuote(nick ? nick : "") << ","
            << "\"channel_id\":" << chId
            << "}";

        freeTs3Mem(uid);
        freeTs3Mem(nick);
    }
    oss << "]";
    freeTs3Mem(ids);
    return oss.str();
}

void sendServerConnectedSnapshot(uint64 scHandlerID) {
    if (!g_initialized.load() || !g_ts3.getConnectionStatus) return;
    int status = STATUS_DISCONNECTED;
    if (g_ts3.getConnectionStatus(scHandlerID, &status) != ERROR_ok || status != STATUS_CONNECTION_ESTABLISHED) {
        return;
    }

    char host[kServerBufSize]{};
    char serverPassword[kServerBufSize]{};
    unsigned short port = 9987;
    bool gotConnectInfo = (g_ts3.getServerConnectInfo != nullptr &&
                           g_ts3.getServerConnectInfo(scHandlerID, host, &port, serverPassword, kServerBufSize) == 0);
    host[sizeof(host) - 1] = '\0';
    serverPassword[sizeof(serverPassword) - 1] = '\0';
    if (!gotConnectInfo || host[0] == '\0') {
        // Fallback to CONNECTION_SERVER_IP/PORT
        anyID selfId = 0;
        if (g_ts3.getClientID && g_ts3.getClientID(scHandlerID, &selfId) == ERROR_ok) {
            char* ipStr = nullptr;
            uint64 p64 = 9987;
            if (g_ts3.getConnectionVariableAsString &&
                g_ts3.getConnectionVariableAsString(scHandlerID, selfId, CONNECTION_SERVER_IP, &ipStr) == ERROR_ok && ipStr) {
                strncpy_s(host, sizeof(host), ipStr, _TRUNCATE);
                freeTs3Mem(ipStr);
            }
            if (g_ts3.getConnectionVariableAsUInt64 &&
                g_ts3.getConnectionVariableAsUInt64(scHandlerID, selfId, CONNECTION_SERVER_PORT, &p64) == ERROR_ok && p64 > 0) {
                port = static_cast<unsigned short>(p64);
            }
        }
    }

    char* serverUid = nullptr;
    char* serverName = nullptr;
    char* serverVersion = nullptr;
    char* capExt = nullptr;
    if (g_ts3.getServerVariableAsString) {
        g_ts3.getServerVariableAsString(scHandlerID, VIRTUALSERVER_UNIQUE_IDENTIFIER, &serverUid);
        g_ts3.getServerVariableAsString(scHandlerID, VIRTUALSERVER_NAME, &serverName);
        g_ts3.getServerVariableAsString(scHandlerID, VIRTUALSERVER_VERSION, &serverVersion);
        g_ts3.getServerVariableAsString(scHandlerID, VIRTUALSERVER_CAPABILITY_EXTENSIONS, &capExt);
    }

    anyID selfClid = 0;
    uint64 channelId = 0;
    char* selfUid = nullptr;
    char* selfNick = nullptr;
    char* chName = nullptr;
    char chPath[kChannelBufSize]{};
    char chPassword[kChannelBufSize]{};

    if (g_ts3.getClientID && g_ts3.getClientID(scHandlerID, &selfClid) == ERROR_ok) {
        if (g_ts3.getClientSelfVariableAsString) {
            g_ts3.getClientSelfVariableAsString(scHandlerID, CLIENT_UNIQUE_IDENTIFIER, &selfUid);
            g_ts3.getClientSelfVariableAsString(scHandlerID, CLIENT_NICKNAME, &selfNick);
        }
        if (g_ts3.getChannelOfClient &&
            g_ts3.getChannelOfClient(scHandlerID, selfClid, &channelId) == ERROR_ok && channelId != 0) {
            if (g_ts3.getChannelVariableAsString) {
                g_ts3.getChannelVariableAsString(scHandlerID, channelId, CHANNEL_NAME, &chName);
            }
            if (g_ts3.getChannelConnectInfo) {
                g_ts3.getChannelConnectInfo(scHandlerID, channelId, chPath, chPassword, kChannelBufSize);
                chPath[sizeof(chPath) - 1] = '\0';
                chPassword[sizeof(chPassword) - 1] = '\0';
            }
        }
    }

    std::string capExtStr = capExt ? capExt : "";
    bool streamP2P = hasStreamP2PExtension(capExtStr);
    std::string clientsJson = buildClientsJsonArray(scHandlerID);

    std::ostringstream oss;
    oss << "{"
        << "\"type\":\"server_connected\","
        << "\"handler_id\":" << scHandlerID << ","
        << "\"host\":" << ts3sb::jsonQuote(host) << ","
        << "\"port\":" << port << ","
        << "\"server_password\":" << ts3sb::jsonQuote(serverPassword) << ","
        << "\"server_uid\":" << ts3sb::jsonQuote(serverUid ? serverUid : "") << ","
        << "\"server_name\":" << ts3sb::jsonQuote(serverName ? serverName : "") << ","
        << "\"server_version\":" << ts3sb::jsonQuote(serverVersion ? serverVersion : "") << ","
        << "\"capability_extensions\":" << ts3sb::jsonQuote(capExtStr) << ","
        << "\"stream_p2p\":" << (streamP2P ? "true" : "false") << ","
        << "\"self_clid\":" << selfClid << ","
        << "\"self_uid\":" << ts3sb::jsonQuote(selfUid ? selfUid : "") << ","
        << "\"self_nick\":" << ts3sb::jsonQuote(selfNick ? selfNick : "") << ","
        << "\"channel_id\":" << channelId << ","
        << "\"channel_name\":" << ts3sb::jsonQuote(chName ? chName : "") << ","
        << "\"channel_path\":" << ts3sb::jsonQuote(chPath) << ","
        << "\"channel_password\":" << ts3sb::jsonQuote(chPassword) << ","
        << "\"clients\":" << clientsJson
        << "}";

    freeTs3Mem(serverUid);
    freeTs3Mem(serverName);
    freeTs3Mem(serverVersion);
    freeTs3Mem(capExt);
    freeTs3Mem(selfUid);
    freeTs3Mem(selfNick);
    freeTs3Mem(chName);

    // Zero sensitive stack buffers before leaving scope.
    SecureZeroMemory(serverPassword, sizeof(serverPassword));
    SecureZeroMemory(chPassword, sizeof(chPassword));

    g_activeHandlerId.store(scHandlerID);
    sendPipeLineSafe(oss.str());

    // Zero-slot TS3<->TS3 discovery: request any currently publishing TS3+TS3StreamBridge peers
    // on this TS6 server to announce their stream directly to us (sent once per connection).
    if (streamP2P) {
        bool shouldSync = false;
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            if (!g_pluginId.empty() && g_syncSentHandlers.insert(scHandlerID).second) {
                shouldSync = true;
            }
        }
        if (shouldSync) {
            sendPluginCommandOnMainThread(scHandlerID, ts3sb::formatPeerSyncCmd(), PluginCommandTarget_SERVER);
        }
    }
}

void sendPluginCommandOnMainThread(uint64_t scHandlerID, const std::string& payload, int targetMode, anyID targetClientId) {
    if (scHandlerID == 0 || payload.empty() || !g_initialized.load() || g_processTerminating.load()) {
        return;
    }
    std::string pluginIdCopy;
    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        pluginIdCopy = g_pluginId;
    }
    if (pluginIdCopy.empty()) return;

    postToMainThread([scHandlerID, pluginIdCopy, payload, targetMode, targetClientId]() {
        if (!g_initialized.load() || g_processTerminating.load() || !g_ts3.sendPluginCommand) {
            return;
        }
        if (g_ts3.getConnectionStatus) {
            int st = STATUS_DISCONNECTED;
            if (g_ts3.getConnectionStatus(scHandlerID, &st) != ERROR_ok || st != STATUS_CONNECTION_ESTABLISHED) {
                return;
            }
        }
        if (targetMode == PluginCommandTarget_CLIENT) {
            if (targetClientId == 0) return;
            anyID ids[2] = { targetClientId, 0 };
            g_ts3.sendPluginCommand(scHandlerID, pluginIdCopy.c_str(), payload.c_str(), targetMode, ids, nullptr);
        } else {
            g_ts3.sendPluginCommand(scHandlerID, pluginIdCopy.c_str(), payload.c_str(), targetMode, nullptr, nullptr);
        }
    });
}

void sendPeerStreamToBackend(const PeerStreamRecord& rec, bool active) {
    std::ostringstream oss;
    oss << "{"
        << "\"type\":\"peer_stream\","
        << "\"handler_id\":" << rec.handlerId << ","
        << "\"active\":" << (active ? "true" : "false") << ","
        << "\"stream_id\":" << ts3sb::jsonQuote(rec.streamId) << ","
        << "\"real_clid\":" << rec.realClid << ","
        << "\"real_uid\":" << ts3sb::jsonQuote(rec.realUid) << ","
        << "\"real_nick\":" << ts3sb::jsonQuote(rec.realNick) << ","
        << "\"companion_clid\":" << rec.companionClid << ","
        << "\"channel_id\":" << rec.channelId << ","
        << "\"source\":" << ts3sb::jsonQuote(rec.source) << ","
        << "\"audio\":" << (rec.audio ? "true" : "false") << ","
        << "\"name\":" << ts3sb::jsonQuote(rec.name)
        << "}";
    sendPipeLineSafe(oss.str());
}

void reconcileLiveStreamsAndNotify(uint64_t handlerId, bool companionJustDisconnected) {
    if (handlerId == 0 || !g_initialized.load() || g_processTerminating.load()) {
        return;
    }

    std::vector<LiveNoticeRecord> started;
    std::vector<LiveNoticeRecord> stopped;
    std::unordered_set<uint64_t> refreshClients;
    std::unordered_set<uint64_t> refreshChannels;
    bool notifyEnabled = true;

    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        notifyEnabled = g_cache.localStreamNotifications;

        std::unordered_map<std::string, LiveNoticeRecord> nextLive;
        if (g_cache.handlerId == handlerId) {
            for (const auto& st : g_cache.activeStreams) {
                if (st.id.empty()) continue;
                LiveNoticeRecord rec{};
                rec.streamId = st.id;
                rec.realClid = (st.realClid != 0) ? st.realClid : st.clid;
                rec.companionClid = st.clid;
                rec.channelId = st.channelId;
                rec.displayNick = !st.realNick.empty() ? st.realNick : (!st.ownerNick.empty() ? st.ownerNick : ("Client #" + std::to_string(rec.realClid)));
                rec.name = st.name.empty() ? "Stream" : st.name;
                rec.source = st.source.empty() ? "screen" : st.source;
                rec.audio = st.audio;
                rec.isSelf = st.isSelf;
                rec.fromPeer = st.viaPeer || (g_peerStreams.find(st.id) != g_peerStreams.end());
                nextLive[st.id] = std::move(rec);
            }
        }

        for (const auto& kv : g_peerStreams) {
            const auto& ps = kv.second;
            if (ps.handlerId != handlerId || ps.streamId.empty()) continue;
            auto it = nextLive.find(ps.streamId);
            if (it == nextLive.end()) {
                LiveNoticeRecord rec{};
                rec.streamId = ps.streamId;
                rec.realClid = ps.realClid;
                rec.companionClid = ps.companionClid;
                rec.channelId = ps.channelId;
                rec.displayNick = !ps.realNick.empty() ? ps.realNick : ("Client #" + std::to_string(ps.realClid));
                rec.name = ps.name.empty() ? "Stream" : ps.name;
                rec.source = ps.source.empty() ? "screen" : ps.source;
                rec.audio = ps.audio;
                rec.isSelf = (!g_cache.publishingStreamId.empty() && ps.streamId == g_cache.publishingStreamId);
                rec.fromPeer = true;
                nextLive[ps.streamId] = std::move(rec);
            } else {
                it->second.fromPeer = true;
                if (ps.realClid != 0) it->second.realClid = ps.realClid;
                if (!ps.realNick.empty()) it->second.displayNick = ps.realNick;
            }
        }

        for (const auto& kv : nextLive) {
            const auto& rec = kv.second;
            if (g_knownLiveStreams.find(kv.first) == g_knownLiveStreams.end()) {
                if (!rec.isSelf) {
                    started.push_back(rec);
                }
                if (rec.realClid != 0) refreshClients.insert(rec.realClid);
                if (rec.companionClid != 0) refreshClients.insert(rec.companionClid);
                if (rec.channelId != 0) refreshChannels.insert(rec.channelId);
            }
        }

        for (const auto& kv : g_knownLiveStreams) {
            const auto& prev = kv.second;
            if (nextLive.find(kv.first) == nextLive.end()) {
                if (prev.realClid != 0) refreshClients.insert(prev.realClid);
                if (prev.companionClid != 0) refreshClients.insert(prev.companionClid);
                if (prev.channelId != 0) refreshChannels.insert(prev.channelId);
                // Suppress false "ended" notifications when our own on-demand Companion merely
                // entered idle standby (non-peer streams disappear from m.tracked on disconnect).
                if (!prev.isSelf && !(companionJustDisconnected && !prev.fromPeer)) {
                    stopped.push_back(prev);
                }
            }
        }

        g_knownLiveStreams = std::move(nextLive);
    }

    if (g_ts3.requestInfoUpdate) {
        scheduleServerInfoUpdate(handlerId);
    }

    if (!refreshClients.empty() || !refreshChannels.empty() || (notifyEnabled && (!started.empty() || !stopped.empty()))) {
        std::vector<uint64_t> clientsVec(refreshClients.begin(), refreshClients.end());
        std::vector<uint64_t> channelsVec(refreshChannels.begin(), refreshChannels.end());
        postToMainThread([handlerId, clientsVec = std::move(clientsVec), channelsVec = std::move(channelsVec),
                          started = std::move(started), stopped = std::move(stopped), notifyEnabled]() {
            if (!g_initialized.load() || g_processTerminating.load()) return;
            if (g_ts3.getConnectionStatus) {
                int st = STATUS_DISCONNECTED;
                if (g_ts3.getConnectionStatus(handlerId, &st) != ERROR_ok || st != STATUS_CONNECTION_ESTABLISHED) {
                    return;
                }
            }
            if (g_ts3.requestInfoUpdate) {
                for (uint64_t chId : channelsVec) {
                    g_ts3.requestInfoUpdate(handlerId, PLUGIN_CHANNEL, chId);
                }
                for (uint64_t cid : clientsVec) {
                    g_ts3.requestInfoUpdate(handlerId, PLUGIN_CLIENT, cid);
                }
            }
            // Local-only notifications via printMessage (never transmits to server or public chat).
            if (notifyEnabled && g_ts3.printMessage) {
                for (const auto& s : started) {
                    std::ostringstream msg;
                    msg << "[color=#22c55e][b]▶[/b][/color] [b]" << sanitizeBBCode(s.displayNick)
                        << "[/b] started a live stream (" << sanitizeBBCode(s.name)
                        << ") — right-click name → [b]Watch Stream[/b]";
                    g_ts3.printMessage(handlerId, msg.str().c_str(), PLUGIN_MESSAGE_TARGET_CHANNEL);
                }
                for (const auto& s : stopped) {
                    std::ostringstream msg;
                    msg << "[color=#888888]■[/color] [b]" << sanitizeBBCode(s.displayNick)
                        << "[/b] ended the stream";
                    g_ts3.printMessage(handlerId, msg.str().c_str(), PLUGIN_MESSAGE_TARGET_CHANNEL);
                }
            }
        });
    }
}

void clearPeerStreamsForClient(uint64_t handlerId, anyID clientId) {
    if (handlerId == 0 || clientId == 0 || !g_initialized.load()) return;
    std::vector<PeerStreamRecord> removed;
    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        for (auto it = g_peerStreams.begin(); it != g_peerStreams.end(); ) {
            if (it->second.handlerId == handlerId &&
                (it->second.realClid == clientId || it->second.companionClid == clientId)) {
                removed.push_back(it->second);
                it = g_peerStreams.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!removed.empty()) {
        for (const auto& rec : removed) {
            sendPeerStreamToBackend(rec, false);
        }
        reconcileLiveStreamsAndNotify(handlerId, false);
    }
}

void sendChannelChanged(uint64 scHandlerID, uint64 channelId) {
    if (!g_initialized.load() || channelId == 0) return;
    char* chName = nullptr;
    char chPath[kChannelBufSize]{};
    char chPassword[kChannelBufSize]{};
    if (g_ts3.getChannelVariableAsString) {
        g_ts3.getChannelVariableAsString(scHandlerID, channelId, CHANNEL_NAME, &chName);
    }
    if (g_ts3.getChannelConnectInfo) {
        g_ts3.getChannelConnectInfo(scHandlerID, channelId, chPath, chPassword, kChannelBufSize);
        chPath[sizeof(chPath) - 1] = '\0';
        chPassword[sizeof(chPassword) - 1] = '\0';
    }

    std::ostringstream oss;
    oss << "{"
        << "\"type\":\"channel_changed\","
        << "\"handler_id\":" << scHandlerID << ","
        << "\"channel_id\":" << channelId << ","
        << "\"channel_name\":" << ts3sb::jsonQuote(chName ? chName : "") << ","
        << "\"channel_path\":" << ts3sb::jsonQuote(chPath) << ","
        << "\"channel_password\":" << ts3sb::jsonQuote(chPassword)
        << "}";

    freeTs3Mem(chName);
    SecureZeroMemory(chPassword, sizeof(chPassword));
    sendPipeLineSafe(oss.str());
}

void sendClientsSnapshot(uint64 scHandlerID) {
    if (!g_initialized.load()) return;
    // Coalesce bursty channel subscription events (max 1 snapshot per 500ms).
    uint64_t nowMs = GetTickCount64();
    uint64_t prev = g_lastClientsSnapshotMs.load();
    if (nowMs - prev < 500 || !g_lastClientsSnapshotMs.compare_exchange_strong(prev, nowMs)) {
        return;
    }
    std::ostringstream oss;
    oss << "{\"type\":\"clients_snapshot\",\"handler_id\":" << scHandlerID
        << ",\"clients\":" << buildClientsJsonArray(scHandlerID) << "}";
    sendPipeLineSafe(oss.str());
}

void sendServerDisconnected(uint64 scHandlerID) {
    if (!g_initialized.load()) return;
    std::ostringstream oss;
    oss << "{\"type\":\"server_disconnected\",\"handler_id\":" << scHandlerID << "}";
    sendPipeLineSafe(oss.str());
    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        g_syncSentHandlers.erase(scHandlerID);
        if (g_publishedAnnounce.handlerId == scHandlerID) {
            g_publishedAnnounce = PublishedAnnounceState{};
        }
        for (auto it = g_peerStreams.begin(); it != g_peerStreams.end(); ) {
            if (it->second.handlerId == scHandlerID) it = g_peerStreams.erase(it);
            else ++it;
        }
        if (g_cache.handlerId == scHandlerID) {
            bool prevNotif = g_cache.localStreamNotifications;
            g_cache = BackendStateCache{};
            g_cache.localStreamNotifications = prevNotif;
            g_knownLiveStreams.clear();
        }
    }
}

void sendUiAction(uint64 scHandlerID, const std::string& action, anyID targetClid = 0, uint64 targetChannelId = 0, const std::string& value = "") {
    if (!g_initialized.load()) return;

    // Auto-restart backend if it exited unexpectedly (synchronized under g_lifecycleMu).
    // Never invoke TS3 UI/logging calls while holding g_lifecycleMu to prevent re-entrancy deadlocks.
    std::string launchErr;
    bool shouldAbort = false;
    {
        std::lock_guard<std::mutex> lk(g_lifecycleMu);
        if (!g_initialized.load() || !g_pipe) {
            shouldAbort = true;
        } else if (g_backend && !g_backend->isRunning()) {
            std::string dllPathCopy;
            std::string ts3PluginDirCopy;
            std::string configDirCopy;
            {
                std::lock_guard<std::mutex> slk(g_stateMu);
                ensureModulePathsLocked();
                dllPathCopy = g_dllPath;
                ts3PluginDirCopy = g_ts3ReportedPluginDir;
                configDirCopy = g_configDir;
            }
            ts3sb::BackendProcess::LaunchConfig cfg{};
            cfg.exePath = ts3sb::resolveBackendExePath(dllPathCopy, ts3PluginDirCopy);
            cfg.workingDir = ts3sb::parentDirOf(cfg.exePath);
            cfg.pipeName = g_pipe->pipeName();
            cfg.sessionToken = g_pipe->sessionToken();
            cfg.pluginDir = cfg.workingDir;
            cfg.configDir = configDirCopy;
            if (!g_backend->start(cfg, launchErr)) {
                shouldAbort = true;
            }
        }
    }
    if (shouldAbort) {
        if (!launchErr.empty()) {
            logMsg("Failed to launch backend: " + launchErr, LogLevel_ERROR, scHandlerID);
            std::string m = "[color=red]TS3StreamBridge: " + sanitizeBBCode(launchErr) + "[/color]";
            postToMainThread([m]() {
                if (g_ts3.printMessageToCurrentTab) {
                    g_ts3.printMessageToCurrentTab(m.c_str());
                }
            });
        }
        return;
    }

    char* targetUid = nullptr;
    char* targetNick = nullptr;
    if (targetClid != 0 && scHandlerID != 0 && g_ts3.getClientVariableAsString) {
        g_ts3.getClientVariableAsString(scHandlerID, targetClid, CLIENT_UNIQUE_IDENTIFIER, &targetUid);
        g_ts3.getClientVariableAsString(scHandlerID, targetClid, CLIENT_NICKNAME, &targetNick);
    }

    std::ostringstream oss;
    oss << "{"
        << "\"type\":\"ui_action\","
        << "\"action\":" << ts3sb::jsonQuote(action) << ","
        << "\"handler_id\":" << scHandlerID << ","
        << "\"target_clid\":" << targetClid << ","
        << "\"target_uid\":" << ts3sb::jsonQuote(targetUid ? targetUid : "") << ","
        << "\"target_nick\":" << ts3sb::jsonQuote(targetNick ? targetNick : "") << ","
        << "\"target_channel_id\":" << targetChannelId;
    if (!value.empty()) {
        oss << ",\"value\":" << ts3sb::jsonQuote(value);
    }
    oss << "}";

    freeTs3Mem(targetUid);
    freeTs3Mem(targetNick);

    sendPipeLineSafe(oss.str());
}

void syncAlreadyConnectedServers() {
    if (!g_initialized.load() || !g_ts3.getServerConnectionHandlerList || !g_ts3.getConnectionStatus) return;
    uint64* handlers = nullptr;
    if (g_ts3.getServerConnectionHandlerList(&handlers) != ERROR_ok || !handlers) return;

    uint64 current = g_ts3.getCurrentServerConnectionHandlerID ? g_ts3.getCurrentServerConnectionHandlerID() : 0;
    uint64 target = 0;
    for (size_t i = 0; handlers[i] != 0; ++i) {
        int st = STATUS_DISCONNECTED;
        if (g_ts3.getConnectionStatus(handlers[i], &st) == ERROR_ok && st == STATUS_CONNECTION_ESTABLISHED) {
            if (handlers[i] == current || target == 0) {
                target = handlers[i];
            }
        }
    }
    freeTs3Mem(handlers);

    if (target != 0) {
        sendServerConnectedSnapshot(target);
    }
}

void handleBackendMessage(const std::string& line) {
    if (!g_initialized.load() || g_processTerminating.load()) return;

    std::string msgType;
    if (!ts3sb::getJsonString(line, "type", msgType)) return;

    if (msgType == "auth") {
        std::string url, tok;
        ts3sb::getJsonString(line, "ui_url", url);
        ts3sb::getJsonString(line, "ui_token", tok);
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            g_uiUrl = url;
            g_uiToken = tok;
        }
        logMsg("Backend authenticated. Local UI at " + url, LogLevel_INFO);
        return;
    }

    if (msgType == "notify_user") {
        uint64_t hid = 0;
        std::string level, message;
        ts3sb::getJsonUInt64(line, "handler_id", hid);
        ts3sb::getJsonString(line, "level", level);
        ts3sb::getJsonString(line, "message", message);
        if (!message.empty()) {
            std::string safeMsg = sanitizeBBCode(message);
            std::string formatted = "[b]TS3StreamBridge:[/b] " + safeMsg;
            if (level == "error") formatted = "[color=red][b]TS3StreamBridge:[/b] " + safeMsg + "[/color]";
            else if (level == "warn") formatted = "[color=orange][b]TS3StreamBridge:[/b] " + safeMsg + "[/color]";
            // Marshal Qt chat output strictly onto TS3's main GUI thread.
            postToMainThread([hid, formatted]() {
                if (hid != 0 && g_ts3.printMessage) {
                    int st = STATUS_DISCONNECTED;
                    if (!g_ts3.getConnectionStatus ||
                        (g_ts3.getConnectionStatus(hid, &st) == ERROR_ok && st != STATUS_DISCONNECTED)) {
                        g_ts3.printMessage(hid, formatted.c_str(), PLUGIN_MESSAGE_TARGET_SERVER);
                        return;
                    }
                }
                if (g_ts3.printMessageToCurrentTab) {
                    g_ts3.printMessageToCurrentTab(formatted.c_str());
                }
            });
        }
        return;
    }

    if (msgType == "state_update") {
        BackendStateCache next{};
        next.localStreamNotifications = true;
        ts3sb::getJsonUInt64(line, "handler_id", next.handlerId);
        ts3sb::getJsonBool(line, "companion_connected", next.companionConnected);
        ts3sb::getJsonUInt64(line, "companion_clid", next.companionClid);
        ts3sb::getJsonString(line, "companion_nick", next.companionNick);
        ts3sb::getJsonString(line, "connection_mode", next.connectionMode);
        ts3sb::getJsonBool(line, "local_stream_notifications", next.localStreamNotifications);
        ts3sb::getJsonBool(line, "stream_p2p", next.streamP2P);
        ts3sb::getJsonString(line, "publishing_stream_id", next.publishingStreamId);
        ts3sb::getJsonString(line, "error", next.lastError);

        auto items = ts3sb::getJsonObjectArray(line, "active_streams");
        for (const auto& obj : items) {
            ActiveStreamInfo info{};
            ts3sb::getJsonString(obj, "id", info.id);
            ts3sb::getJsonUInt64(obj, "clid", info.clid);
            ts3sb::getJsonString(obj, "owner_uid", info.ownerUid);
            ts3sb::getJsonString(obj, "owner_nick", info.ownerNick);
            ts3sb::getJsonUInt64(obj, "real_clid", info.realClid);
            ts3sb::getJsonString(obj, "real_uid", info.realUid);
            ts3sb::getJsonString(obj, "real_nick", info.realNick);
            ts3sb::getJsonUInt64(obj, "channel_id", info.channelId);
            ts3sb::getJsonString(obj, "name", info.name);
            ts3sb::getJsonString(obj, "source", info.source);
            ts3sb::getJsonBool(obj, "audio", info.audio);
            ts3sb::getJsonUInt64(obj, "viewers", info.viewers);
            ts3sb::getJsonBool(obj, "watching", info.watching);
            ts3sb::getJsonBool(obj, "is_self", info.isSelf);
            ts3sb::getJsonBool(obj, "via_peer", info.viaPeer);
            if (!info.id.empty()) {
                next.activeStreams.push_back(std::move(info));
            }
        }

        uint64_t notifyHandler = next.handlerId;
        bool companionJustDisconnected = false;
        std::string stopBroadcastCmd;
        uint64_t stopBroadcastHandler = 0;
        std::string liveBroadcastCmd;
        uint64_t liveBroadcastHandler = 0;

        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            companionJustDisconnected = (g_cache.handlerId == next.handlerId &&
                                         g_cache.companionConnected && !next.companionConnected);

            // Track local publishing transitions for zero-slot TS3<->TS3 sendPluginCommand announcements.
            PublishedAnnounceState nextPub{};
            if (!next.publishingStreamId.empty() && next.handlerId != 0) {
                nextPub.handlerId = next.handlerId;
                nextPub.streamId = next.publishingStreamId;
                nextPub.companionClid = next.companionClid;
                nextPub.source = "screen";
                nextPub.name = "Stream";
                for (const auto& st : next.activeStreams) {
                    if (st.id == next.publishingStreamId || st.isSelf) {
                        if (st.clid != 0) nextPub.companionClid = st.clid;
                        nextPub.channelId = st.channelId;
                        nextPub.audio = st.audio;
                        if (!st.source.empty()) nextPub.source = st.source;
                        if (!st.name.empty()) nextPub.name = st.name;
                        break;
                    }
                }
            }

            if (!g_publishedAnnounce.streamId.empty() && g_publishedAnnounce.streamId != nextPub.streamId) {
                stopBroadcastCmd = ts3sb::formatPeerStopCmd(g_publishedAnnounce.streamId);
                stopBroadcastHandler = g_publishedAnnounce.handlerId;
            }
            if (!nextPub.streamId.empty() &&
                (nextPub.streamId != g_publishedAnnounce.streamId ||
                 nextPub.companionClid != g_publishedAnnounce.companionClid ||
                 nextPub.channelId != g_publishedAnnounce.channelId ||
                 nextPub.name != g_publishedAnnounce.name ||
                 nextPub.audio != g_publishedAnnounce.audio ||
                 nextPub.source != g_publishedAnnounce.source)) {
                liveBroadcastCmd = ts3sb::formatPeerLiveCmd(
                    nextPub.streamId, nextPub.companionClid, nextPub.channelId,
                    nextPub.audio, nextPub.source, nextPub.name
                );
                liveBroadcastHandler = nextPub.handlerId;
            }
            g_publishedAnnounce = std::move(nextPub);
            g_cache = std::move(next);
        }

        if (!stopBroadcastCmd.empty() && stopBroadcastHandler != 0) {
            sendPluginCommandOnMainThread(stopBroadcastHandler, stopBroadcastCmd, PluginCommandTarget_SERVER);
        }
        if (!liveBroadcastCmd.empty() && liveBroadcastHandler != 0) {
            sendPluginCommandOnMainThread(liveBroadcastHandler, liveBroadcastCmd, PluginCommandTarget_SERVER);
        }

        // Reconcile unified live streams, emit local-only start/stop notifications (if enabled),
        // and marshal requestInfoUpdate strictly onto TS3's main GUI thread.
        if (notifyHandler != 0) {
            reconcileLiveStreamsAndNotify(notifyHandler, companionJustDisconnected);
        }
        return;
    }
}

void startBackendServices() {
    std::string dllPathCopy;
    std::string ts3PluginDirCopy;
    std::string configDirCopy;
    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        ensureModulePathsLocked();
        dllPathCopy = g_dllPath;
        ts3PluginDirCopy = g_ts3ReportedPluginDir;
        configDirCopy = g_configDir;
    }

    std::string startedExe;
    std::string startErr;
    bool pipeFailed = false;
    {
        std::lock_guard<std::mutex> lk(g_lifecycleMu);
        if (!g_initialized.load()) return;

        if (!g_pipe) {
            auto pipe = std::make_unique<ts3sb::PipeServer>();
            bool pipeOk = pipe->start(
                [](const std::string& line) { handleBackendMessage(line); },
                []() { postToMainThread([]() { syncAlreadyConnectedServers(); }); },
                []() {
                    if (g_initialized.load() && !g_processTerminating.load()) {
                        logMsg("Backend IPC disconnected.", LogLevel_WARNING);
                    }
                }
            );
            if (!pipeOk) {
                pipeFailed = true;
            } else {
                g_pipe = std::move(pipe);
            }
        }

        if (!pipeFailed && g_pipe) {
            if (!g_backend) {
                g_backend = std::make_unique<ts3sb::BackendProcess>();
            }
            if (!g_backend->isRunning()) {
                ts3sb::BackendProcess::LaunchConfig cfg{};
                cfg.exePath = ts3sb::resolveBackendExePath(dllPathCopy, ts3PluginDirCopy);
                cfg.workingDir = ts3sb::parentDirOf(cfg.exePath);
                cfg.pipeName = g_pipe->pipeName();
                cfg.sessionToken = g_pipe->sessionToken();
                cfg.pluginDir = cfg.workingDir;
                cfg.configDir = configDirCopy;

                if (g_backend->start(cfg, startErr)) {
                    startedExe = cfg.exePath;
                }
            }
        }
    }

    if (pipeFailed) {
        logMsg("Failed to start Named Pipe IPC server.", LogLevel_ERROR);
    } else if (!startedExe.empty()) {
        logMsg("Started TS3StreamBridge backend: " + startedExe, LogLevel_INFO);
    } else if (!startErr.empty()) {
        logMsg("Backend start deferred/failed: " + startErr, LogLevel_WARNING);
    }
}

struct PluginMenuItem* createMenuItem(enum PluginMenuType type, int id, const char* text, const char* icon) {
    auto* item = static_cast<struct PluginMenuItem*>(std::malloc(sizeof(struct PluginMenuItem)));
    if (!item) return nullptr;
    item->type = type;
    item->id = id;
    strcpy_s(item->text, PLUGIN_MENU_BUFSZ, text ? text : "");
    strcpy_s(item->icon, PLUGIN_MENU_BUFSZ, icon ? icon : "");
    return item;
}

struct PluginHotkey* createHotkey(const char* keyword, const char* description) {
    auto* hk = static_cast<struct PluginHotkey*>(std::malloc(sizeof(struct PluginHotkey)));
    if (!hk) return nullptr;
    strcpy_s(hk->keyword, PLUGIN_HOTKEY_BUFSZ, keyword ? keyword : "");
    strcpy_s(hk->description, PLUGIN_HOTKEY_BUFSZ, description ? description : "");
    return hk;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE /*hinstDLL*/, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_DETACH && lpvReserved != nullptr) {
        // Process is terminating abnormally without ts3plugin_shutdown().
        // Never wait on threads or acquire locks under the OS loader lock.
        try {
            g_processTerminating.store(true);
            g_initialized.store(false);
            if (auto* pipe = g_pipe.release()) {
                pipe->stop(true);
            }
            (void)g_backend.release();
        } catch (...) {
        }
    }
    return TRUE;
}

extern "C" {

PLUGINS_EXPORTDLL const char* ts3plugin_name() {
    return PLUGIN_NAME;
}

PLUGINS_EXPORTDLL const char* ts3plugin_version() {
    return PLUGIN_VERSION;
}

PLUGINS_EXPORTDLL int ts3plugin_apiVersion() {
    return PLUGIN_API_VERSION;
}

PLUGINS_EXPORTDLL const char* ts3plugin_author() {
    return PLUGIN_AUTHOR;
}

PLUGINS_EXPORTDLL const char* ts3plugin_description() {
    return PLUGIN_DESCRIPTION;
}

PLUGINS_EXPORTDLL void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) {
    g_ts3 = funcs;
}

PLUGINS_EXPORTDLL void ts3plugin_shutdown();

PLUGINS_EXPORTDLL int ts3plugin_init() {
    try {
        g_processTerminating.store(false);
        g_mainThreadId.store(GetCurrentThreadId());
        createUiDispatchWindow();

        char configPath[kPathBufSize]{};
        if (g_ts3.getConfigPath) {
            g_ts3.getConfigPath(configPath, kPathBufSize);
            configPath[sizeof(configPath) - 1] = '\0';
        }
        std::string dllPathCopy;
        std::string pluginDirCopy;
        std::string configDirCopy;
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            ensureModulePathsLocked();
            g_configDir = ts3sb::resolveConfigDir(std::string(configPath), g_pluginDir);
            dllPathCopy = g_dllPath;
            pluginDirCopy = g_pluginDir;
            configDirCopy = g_configDir;
        }
        g_initialized.store(true);
        logMsg("TS3StreamBridge plugin initialized (API 26); dll=" + dllPathCopy +
               "; pluginDir=" + pluginDirCopy + "; configDir=" + configDirCopy, LogLevel_INFO);
        startBackendServices();
        return 0;
    } catch (...) {
        ts3plugin_shutdown();
        return 1;
    }
}

PLUGINS_EXPORTDLL void ts3plugin_shutdown() {
    try {
        logMsg("TS3StreamBridge plugin shutting down.", LogLevel_INFO);

        // Best-effort TS3<->TS3 STOP broadcast before clearing initialized state.
        {
            std::string stopCmd;
            uint64_t stopHid = 0;
            std::string pidCopy;
            {
                std::lock_guard<std::mutex> lk(g_stateMu);
                if (!g_publishedAnnounce.streamId.empty() && g_publishedAnnounce.handlerId != 0 && !g_pluginId.empty()) {
                    stopCmd = ts3sb::formatPeerStopCmd(g_publishedAnnounce.streamId);
                    stopHid = g_publishedAnnounce.handlerId;
                    pidCopy = g_pluginId;
                }
            }
            if (!stopCmd.empty() && stopHid != 0 && g_ts3.sendPluginCommand) {
                int st = STATUS_DISCONNECTED;
                if (!g_ts3.getConnectionStatus ||
                    (g_ts3.getConnectionStatus(stopHid, &st) == ERROR_ok && st == STATUS_CONNECTION_ESTABLISHED)) {
                    g_ts3.sendPluginCommand(stopHid, pidCopy.c_str(), stopCmd.c_str(), PluginCommandTarget_SERVER, nullptr, nullptr);
                }
            }
        }

        g_initialized.store(false);

        // Clear any pending queued tasks before stopping background threads.
        {
            std::lock_guard<std::mutex> lk(g_uiQueueMu);
            g_uiQueue.clear();
            g_infoUpdatePending = false;
            g_clientsSnapshotPending = false;
        }

        std::unique_ptr<ts3sb::BackendProcess> backend;
        std::unique_ptr<ts3sb::PipeServer> pipe;
        {
            std::lock_guard<std::mutex> lk(g_lifecycleMu);
            if (g_pipe) {
                g_pipe->sendLine("{\"type\":\"shutdown\"}");
            }
            backend = std::move(g_backend);
            pipe = std::move(g_pipe);
        }

        if (backend) {
            backend->stop(2500);
        }
        if (pipe) {
            pipe->stop(false);
        }

        // Destroy HWND_MESSAGE only after PipeServer::worker_ has exited to avoid HWND recycle races.
        destroyUiDispatchWindow();

        std::lock_guard<std::mutex> lk(g_stateMu);
        g_pluginId.clear();
        g_cache = BackendStateCache{};
        g_peerStreams.clear();
        g_knownLiveStreams.clear();
        g_publishedAnnounce = PublishedAnnounceState{};
        g_syncSentHandlers.clear();
        g_syncReplyCooldownMs.clear();
        g_lastSyncReplyGlobalMs = 0;
        g_mainThreadId.store(0);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL int ts3plugin_offersConfigure() {
    return PLUGIN_OFFERS_CONFIGURE_NEW_THREAD;
}

PLUGINS_EXPORTDLL void ts3plugin_configure(void* /*handle*/, void* /*qParentWidget*/) {
    try {
        // Never touch qParentWidget (zero Qt ABI coupling); open Settings in WebView2 panel.
        postToMainThread([]() {
            uint64 sc = g_ts3.getCurrentServerConnectionHandlerID ? g_ts3.getCurrentServerConnectionHandlerID() : 0;
            sendUiAction(sc, "open_settings");
        });
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_registerPluginID(const char* id) {
    try {
        char pluginPath[kPathBufSize]{};
        if (g_ts3.getPluginPath && id) {
            g_ts3.getPluginPath(pluginPath, kPathBufSize, id);
            pluginPath[sizeof(pluginPath) - 1] = '\0';
        }
        std::string pluginDirCopy;
        std::string ts3ReportedCopy;
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            g_pluginId = id ? id : "";
            ensureModulePathsLocked();
            ts3ReportedCopy = ts3sb::normalizePath(std::string(pluginPath));
            if (!ts3ReportedCopy.empty() && ts3sb::isAbsolutePath(ts3ReportedCopy)) {
                g_ts3ReportedPluginDir = ts3ReportedCopy;
            }
            pluginDirCopy = g_pluginDir;
        }
        logMsg("Registered pluginID; dllDir=" + pluginDirCopy + "; ts3PluginPath=" + ts3ReportedCopy, LogLevel_INFO);
        if (g_initialized.load()) {
            startBackendServices();
        }
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL const char* ts3plugin_commandKeyword() {
    return "ts3streambridge";
}

PLUGINS_EXPORTDLL int ts3plugin_processCommand(uint64 serverConnectionHandlerID, const char* command) {
    try {
        std::string cmd = command ? command : "";
        while (!cmd.empty() && cmd.front() == ' ') cmd.erase(cmd.begin());

        if (cmd.empty() || cmd == "open" || cmd == "panel") {
            sendUiAction(serverConnectionHandlerID, "open_panel");
            return 0;
        }
        if (cmd == "start") {
            sendUiAction(serverConnectionHandlerID, "start_stream");
            return 0;
        }
        if (cmd == "stop") {
            sendUiAction(serverConnectionHandlerID, "stop_stream");
            return 0;
        }
        if (cmd == "refresh") {
            sendUiAction(serverConnectionHandlerID, "refresh_streams");
            return 0;
        }
        if (cmd == "settings") {
            sendUiAction(serverConnectionHandlerID, "open_settings");
            return 0;
        }
        if (cmd == "notifications on") {
            sendUiAction(serverConnectionHandlerID, "set_local_notifications", 0, 0, "on");
            return 0;
        }
        if (cmd == "notifications off") {
            sendUiAction(serverConnectionHandlerID, "set_local_notifications", 0, 0, "off");
            return 0;
        }
        if (cmd.rfind("watch ", 0) == 0) {
            anyID target = static_cast<anyID>(std::atoi(cmd.c_str() + 6));
            sendUiAction(serverConnectionHandlerID, "watch_client", target);
            return 0;
        }
        if (cmd == "status") {
            bool backendRunning = false;
            bool ipcAuthed = false;
            {
                std::lock_guard<std::mutex> llk(g_lifecycleMu);
                backendRunning = (g_backend && g_backend->isRunning());
                ipcAuthed = (g_pipe && g_pipe->isAuthenticated());
            }
            std::ostringstream oss;
            {
                std::lock_guard<std::mutex> lk(g_stateMu);
                oss << "[b]TS3StreamBridge Status[/b]: "
                    << "backend=" << (backendRunning ? "running" : "stopped")
                    << ", ipc=" << (ipcAuthed ? "connected" : "disconnected")
                    << ", stream_p2p=" << (g_cache.streamP2P ? "yes" : "no")
                    << ", companion=" << (g_cache.companionConnected ? "connected" : "idle")
                    << " (" << (g_cache.connectionMode.empty() ? "unknown" : sanitizeBBCode(g_cache.connectionMode)) << ")"
                    << ", active_streams=" << g_cache.activeStreams.size();
                if (!g_cache.lastError.empty()) {
                    oss << ", error=" << sanitizeBBCode(g_cache.lastError);
                }
            }
            std::string msg = oss.str();
            postToMainThread([msg]() {
                if (g_ts3.printMessageToCurrentTab) {
                    g_ts3.printMessageToCurrentTab(msg.c_str());
                }
            });
            return 0;
        }
        postToMainThread([]() {
            if (g_ts3.printMessageToCurrentTab) {
                g_ts3.printMessageToCurrentTab("Usage: /ts3streambridge [open|status|watch <clid>|start|stop|refresh|settings|notifications on|off]");
            }
        });
        return 0;
    } catch (...) {
        return 1;
    }
}

PLUGINS_EXPORTDLL void ts3plugin_currentServerConnectionChanged(uint64 serverConnectionHandlerID) {
    try {
        if (!g_initialized.load() || serverConnectionHandlerID == 0) return;
        g_activeHandlerId.store(serverConnectionHandlerID);
        postToMainThread([serverConnectionHandlerID]() {
            sendServerConnectedSnapshot(serverConnectionHandlerID);
        });
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL const char* ts3plugin_infoTitle() {
    return "TS3StreamBridge";
}

PLUGINS_EXPORTDLL void ts3plugin_infoData(uint64 serverConnectionHandlerID, uint64 id, enum PluginItemType type, char** data) {
    if (!data) return;
    *data = nullptr;
    if (!g_initialized.load()) return;

    try {
        std::string text;
        if (type == PLUGIN_SERVER) {
            std::lock_guard<std::mutex> lk(g_stateMu);
            if (g_cache.handlerId == serverConnectionHandlerID && g_cache.streamP2P) {
                std::ostringstream oss;
                if (!g_cache.publishingStreamId.empty()) {
                    oss << "[color=red][b]● LIVE[/b][/color] | ";
                }
                oss << "[color=green]TS6 Streaming[/color]";
                if (!g_cache.activeStreams.empty()) {
                    oss << " | Active streams: [b]" << g_cache.activeStreams.size() << "[/b]";
                }
                if (g_cache.companionConnected) {
                    oss << " | Companion active";
                } else {
                    oss << " | Standby (on-demand)";
                }
                if (!g_cache.lastError.empty()) {
                    oss << "\n[color=red]" << sanitizeBBCode(g_cache.lastError) << "[/color]";
                }
                text = oss.str();
            }
        } else if (type == PLUGIN_CLIENT) {
            anyID clid = static_cast<anyID>(id);
            anyID selfId = 0;
            if (g_ts3.getClientID) {
                g_ts3.getClientID(serverConnectionHandlerID, &selfId);
            }
            char* uidPtr = nullptr;
            char* nickPtr = nullptr;
            if (g_ts3.getClientVariableAsString) {
                g_ts3.getClientVariableAsString(serverConnectionHandlerID, clid, CLIENT_UNIQUE_IDENTIFIER, &uidPtr);
                g_ts3.getClientVariableAsString(serverConnectionHandlerID, clid, CLIENT_NICKNAME, &nickPtr);
            }
            std::string uid = uidPtr ? uidPtr : "";
            std::string nick = nickPtr ? nickPtr : "";
            freeTs3Mem(uidPtr);
            freeTs3Mem(nickPtr);

            std::lock_guard<std::mutex> lk(g_stateMu);
            if (g_cache.handlerId == serverConnectionHandlerID) {
                if (selfId != 0 && clid == selfId && !g_cache.publishingStreamId.empty()) {
                    text = "[color=#22c55e][b]▶ Streaming live[/b][/color] — Screen sharing active";
                }
                if (text.empty()) {
                    for (const auto& st : g_cache.activeStreams) {
                        bool matched = (st.realClid != 0 && st.realClid == clid) ||
                                       (st.clid == clid) ||
                                       (!uid.empty() && ((st.realUid == uid) || (st.ownerUid == uid))) ||
                                       (!nick.empty() && ((st.realNick == nick) || (st.ownerNick == nick)));
                        if (matched) {
                            std::ostringstream oss;
                            oss << "[color=#22c55e][b]▶ Streaming live[/b][/color] — " << sanitizeBBCode(st.name)
                                << " (" << sanitizeBBCode(st.source.empty() ? "screen" : st.source)
                                << (st.audio ? ", audio" : "")
                                << ") — Right-click → Watch Stream";
                            text = oss.str();
                            break;
                        }
                    }
                }
            }
            if (text.empty()) {
                for (const auto& kv : g_peerStreams) {
                    const auto& ps = kv.second;
                    if (ps.handlerId != serverConnectionHandlerID) continue;
                    bool matched = (ps.realClid == clid) ||
                                   (ps.companionClid != 0 && ps.companionClid == clid) ||
                                   (!uid.empty() && ps.realUid == uid);
                    if (matched) {
                        std::ostringstream oss;
                        oss << "[color=#22c55e][b]▶ Streaming live[/b][/color] — " << sanitizeBBCode(ps.name)
                            << " (" << sanitizeBBCode(ps.source.empty() ? "screen" : ps.source)
                            << (ps.audio ? ", audio" : "")
                            << ") — Right-click → Watch Stream";
                        text = oss.str();
                        break;
                    }
                }
            }
        } else if (type == PLUGIN_CHANNEL) {
            std::lock_guard<std::mutex> lk(g_stateMu);
            std::vector<std::string> liveNames;
            std::unordered_set<std::string> seenIds;
            if (g_cache.handlerId == serverConnectionHandlerID) {
                for (const auto& st : g_cache.activeStreams) {
                    if (st.channelId == id && seenIds.insert(st.id).second) {
                        liveNames.push_back(!st.realNick.empty() ? st.realNick : st.ownerNick);
                    }
                }
            }
            for (const auto& kv : g_peerStreams) {
                const auto& ps = kv.second;
                if (ps.handlerId == serverConnectionHandlerID && ps.channelId == id && seenIds.insert(ps.streamId).second) {
                    liveNames.push_back(ps.realNick);
                }
            }
            if (!liveNames.empty()) {
                std::ostringstream oss;
                oss << "[color=#22c55e][b]▶ " << liveNames.size()
                    << (liveNames.size() == 1 ? " live stream" : " live streams") << "[/b][/color]";
                bool first = true;
                for (const auto& nm : liveNames) {
                    if (nm.empty()) continue;
                    oss << (first ? " (" : ", ") << sanitizeBBCode(nm);
                    first = false;
                }
                if (!first) oss << ")";
                text = oss.str();
            }
        }

        if (!text.empty()) {
            *data = static_cast<char*>(std::malloc(text.size() + 1));
            if (*data) {
                std::memcpy(*data, text.c_str(), text.size() + 1);
            }
        }
    } catch (...) {
        *data = nullptr;
    }
}

PLUGINS_EXPORTDLL void ts3plugin_freeMemory(void* data) {
    std::free(data);
}

PLUGINS_EXPORTDLL int ts3plugin_requestAutoload() {
    return 1;
}

PLUGINS_EXPORTDLL void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    {
        std::string dllCopy;
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            ensureModulePathsLocked();
            dllCopy = g_dllPath;
        }
        std::string iconPath = ts3sb::resolveMenuIconPath(dllCopy, "stream_live.png");
        if (!iconPath.empty() && ts3sb::isRegularFile(iconPath)) {
            logMsg("Menu icon verified: " + iconPath, LogLevel_INFO);
        } else {
            logMsg("Menu icon NOT found at TS3 3.6 expected path: " + iconPath, LogLevel_WARNING);
        }
    }
    if (menuIcon) {
        *menuIcon = static_cast<char*>(std::malloc(PLUGIN_MENU_BUFSZ));
        if (*menuIcon) {
            strcpy_s(*menuIcon, PLUGIN_MENU_BUFSZ, "stream_live.png");
        }
    }
    if (!menuItems) return;
    constexpr size_t kCount = 9;
    *menuItems = static_cast<struct PluginMenuItem**>(std::malloc(sizeof(struct PluginMenuItem*) * (kCount + 1)));
    if (!*menuItems) return;
    size_t n = 0;
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_CLIENT,  MENU_CLIENT_WATCH,         "Watch Stream", "stream_live.png");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_CHANNEL, MENU_CHANNEL_OPEN_PANEL,   "Open TS3StreamBridge Panel", "stream_live.png");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_CHANNEL, MENU_CHANNEL_START_STREAM, "Share Screen/Window...", "");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_CHANNEL, MENU_CHANNEL_STOP_STREAM,  "Stop Stream", "");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_GLOBAL,  MENU_GLOBAL_OPEN_PANEL,    "Open TS3StreamBridge Panel", "stream_live.png");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_GLOBAL,  MENU_GLOBAL_START_STREAM,  "Share Screen/Window...", "");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_GLOBAL,  MENU_GLOBAL_STOP_STREAM,   "Stop Stream", "");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_GLOBAL,  MENU_GLOBAL_REFRESH,       "Refresh Streams", "");
    (*menuItems)[n++] = createMenuItem(PLUGIN_MENU_TYPE_GLOBAL,  MENU_GLOBAL_SETTINGS,      "Advanced Settings...", "");
    (*menuItems)[n++] = nullptr;
    assert(n == kCount + 1);
}

PLUGINS_EXPORTDLL void ts3plugin_initHotkeys(struct PluginHotkey*** hotkeys) {
    if (!hotkeys) return;
    constexpr size_t kCount = 3;
    *hotkeys = static_cast<struct PluginHotkey**>(std::malloc(sizeof(struct PluginHotkey*) * (kCount + 1)));
    if (!*hotkeys) return;
    size_t n = 0;
    (*hotkeys)[n++] = createHotkey("open_panel", "Open TS3StreamBridge Panel");
    (*hotkeys)[n++] = createHotkey("start_stream", "Start Stream");
    (*hotkeys)[n++] = createHotkey("stop_stream", "Stop Stream");
    (*hotkeys)[n++] = nullptr;
    assert(n == kCount + 1);
}

PLUGINS_EXPORTDLL void ts3plugin_onConnectStatusChangeEvent(uint64 serverConnectionHandlerID, int newStatus, unsigned int /*errorNumber*/) {
    try {
        if (!g_initialized.load()) return;
        if (newStatus == STATUS_CONNECTION_ESTABLISHED) {
            postToMainThread([serverConnectionHandlerID]() {
                sendServerConnectedSnapshot(serverConnectionHandlerID);
            });
        } else if (newStatus == STATUS_DISCONNECTED) {
            sendServerDisconnected(serverConnectionHandlerID);
        }
    } catch (...) {
    }
}

static void handlePossibleSelfMove(uint64 scHandlerID, anyID clientID, uint64 newChannelID) {
    if (!g_initialized.load()) return;
    if (newChannelID == 0) {
        clearPeerStreamsForClient(scHandlerID, clientID);
    } else {
        std::vector<PeerStreamRecord> moved;
        {
            std::lock_guard<std::mutex> lk(g_stateMu);
            for (auto& kv : g_peerStreams) {
                if (kv.second.handlerId == scHandlerID && kv.second.realClid == clientID &&
                    kv.second.channelId != newChannelID) {
                    kv.second.channelId = newChannelID;
                    moved.push_back(kv.second);
                }
            }
        }
        for (const auto& rec : moved) {
            sendPeerStreamToBackend(rec, true);
        }
        if (!moved.empty()) {
            reconcileLiveStreamsAndNotify(scHandlerID, false);
        }
    }
    postToMainThread([scHandlerID, clientID, newChannelID]() {
        anyID selfId = 0;
        if (g_ts3.getClientID && g_ts3.getClientID(scHandlerID, &selfId) == ERROR_ok) {
            if (clientID == selfId) {
                sendChannelChanged(scHandlerID, newChannelID);
            }
        }
        sendClientsSnapshot(scHandlerID);
    });
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 newChannelID, int /*visibility*/, const char* /*moveMessage*/) {
    try {
        handlePossibleSelfMove(serverConnectionHandlerID, clientID, newChannelID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveMovedEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 newChannelID, int /*visibility*/, anyID /*moverID*/, const char* /*moverName*/, const char* /*moverUniqueIdentifier*/, const char* /*moveMessage*/) {
    try {
        handlePossibleSelfMove(serverConnectionHandlerID, clientID, newChannelID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveSubscriptionEvent(uint64 serverConnectionHandlerID, anyID /*clientID*/, uint64 /*oldChannelID*/, uint64 /*newChannelID*/, int /*visibility*/) {
    try {
        scheduleClientsSnapshot(serverConnectionHandlerID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveTimeoutEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 newChannelID, int /*visibility*/, const char* /*timeoutMessage*/) {
    try {
        if (newChannelID == 0) {
            clearPeerStreamsForClient(serverConnectionHandlerID, clientID);
        }
        scheduleClientsSnapshot(serverConnectionHandlerID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientKickFromChannelEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 newChannelID, int /*visibility*/, anyID /*kickerID*/, const char* /*kickerName*/, const char* /*kickerUniqueIdentifier*/, const char* /*kickMessage*/) {
    try {
        handlePossibleSelfMove(serverConnectionHandlerID, clientID, newChannelID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientKickFromServerEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 /*newChannelID*/, int /*visibility*/, anyID /*kickerID*/, const char* /*kickerName*/, const char* /*kickerUniqueIdentifier*/, const char* /*kickMessage*/) {
    try {
        if (!g_initialized.load()) return;
        clearPeerStreamsForClient(serverConnectionHandlerID, clientID);
        postToMainThread([serverConnectionHandlerID, clientID]() {
            anyID selfId = 0;
            if (g_ts3.getClientID && g_ts3.getClientID(serverConnectionHandlerID, &selfId) == ERROR_ok && clientID == selfId) {
                sendServerDisconnected(serverConnectionHandlerID);
            } else {
                sendClientsSnapshot(serverConnectionHandlerID);
            }
        });
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onClientBanFromServerEvent(uint64 serverConnectionHandlerID, anyID clientID, uint64 /*oldChannelID*/, uint64 /*newChannelID*/, int /*visibility*/, anyID /*kickerID*/, const char* /*kickerName*/, const char* /*kickerUniqueIdentifier*/, uint64 /*time*/, const char* /*kickMessage*/) {
    try {
        if (!g_initialized.load()) return;
        clearPeerStreamsForClient(serverConnectionHandlerID, clientID);
        scheduleClientsSnapshot(serverConnectionHandlerID);
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onPluginCommandEvent(
    uint64 serverConnectionHandlerID,
    const char* /*pluginName*/,
    const char* pluginCommand,
    anyID invokerClientID,
    const char* invokerName,
    const char* invokerUniqueIdentity
) {
    try {
        if (!g_initialized.load() || g_processTerminating.load() || !pluginCommand || invokerClientID == 0) {
            return;
        }
        ts3sb::PeerCmd cmd{};
        if (!ts3sb::parsePeerCmd(pluginCommand, cmd)) {
            return;
        }

        // Ignore self echoes of our own sendPluginCommand broadcasts.
        anyID selfId = 0;
        if (g_ts3.getClientID && g_ts3.getClientID(serverConnectionHandlerID, &selfId) == ERROR_ok &&
            selfId != 0 && invokerClientID == selfId) {
            return;
        }

        if (cmd.kind == ts3sb::PeerCmdKind::Sync) {
            std::string replyCmd;
            uint64_t nowMs = GetTickCount64();
            {
                std::lock_guard<std::mutex> lk(g_stateMu);
                if (g_publishedAnnounce.handlerId == serverConnectionHandlerID &&
                    !g_publishedAnnounce.streamId.empty()) {
                    bool globalOk = (nowMs - g_lastSyncReplyGlobalMs) >= 200;
                    uint64_t& lastPeerMs = g_syncReplyCooldownMs[invokerClientID];
                    bool peerOk = (lastPeerMs == 0 || (nowMs - lastPeerMs) >= 2000);
                    if (globalOk && peerOk) {
                        g_lastSyncReplyGlobalMs = nowMs;
                        lastPeerMs = nowMs;
                        if (g_syncReplyCooldownMs.size() > 256) {
                            g_syncReplyCooldownMs.clear();
                        }
                        replyCmd = ts3sb::formatPeerLiveCmd(
                            g_publishedAnnounce.streamId,
                            g_publishedAnnounce.companionClid,
                            g_publishedAnnounce.channelId,
                            g_publishedAnnounce.audio,
                            g_publishedAnnounce.source,
                            g_publishedAnnounce.name
                        );
                    }
                }
            }
            if (!replyCmd.empty()) {
                sendPluginCommandOnMainThread(serverConnectionHandlerID, replyCmd, PluginCommandTarget_CLIENT, invokerClientID);
            }
            return;
        }

        if (cmd.kind == ts3sb::PeerCmdKind::Live) {
            uint64_t resolvedChId = cmd.channelId;
            if (resolvedChId == 0 && g_ts3.getChannelOfClient) {
                uint64 ch = 0;
                if (g_ts3.getChannelOfClient(serverConnectionHandlerID, invokerClientID, &ch) == ERROR_ok) {
                    resolvedChId = ch;
                }
            }
            PeerStreamRecord rec{};
            rec.handlerId = serverConnectionHandlerID;
            rec.streamId = cmd.streamId;
            rec.realClid = invokerClientID;
            rec.realUid = invokerUniqueIdentity ? invokerUniqueIdentity : "";
            rec.realNick = invokerName ? invokerName : "";
            rec.companionClid = cmd.companionClid;
            rec.channelId = resolvedChId;
            rec.source = cmd.source;
            rec.audio = cmd.audio;
            rec.name = cmd.name;

            bool stored = false;
            {
                std::lock_guard<std::mutex> lk(g_stateMu);
                // Prevent cross-client overwrite of an existing stream owned by another invoker
                // and bound table size against hostile flood.
                auto it = g_peerStreams.find(rec.streamId);
                if (it != g_peerStreams.end()) {
                    if (it->second.realClid == invokerClientID) {
                        it->second = rec;
                        stored = true;
                    }
                } else if (g_peerStreams.size() < 256) {
                    g_peerStreams[rec.streamId] = rec;
                    stored = true;
                }
            }
            if (stored) {
                sendPeerStreamToBackend(rec, true);
                reconcileLiveStreamsAndNotify(serverConnectionHandlerID, false);
            }
            return;
        }

        if (cmd.kind == ts3sb::PeerCmdKind::Stop) {
            PeerStreamRecord removed{};
            bool didRemove = false;
            {
                std::lock_guard<std::mutex> lk(g_stateMu);
                auto it = g_peerStreams.find(cmd.streamId);
                // Only the authenticated stream owner (invokerClientID) can stop their peer announcement.
                if (it != g_peerStreams.end() && it->second.handlerId == serverConnectionHandlerID &&
                    it->second.realClid == invokerClientID) {
                    removed = it->second;
                    g_peerStreams.erase(it);
                    didRemove = true;
                }
            }
            if (didRemove) {
                sendPeerStreamToBackend(removed, false);
                reconcileLiveStreamsAndNotify(serverConnectionHandlerID, false);
            }
            return;
        }
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onMenuItemEvent(uint64 serverConnectionHandlerID, enum PluginMenuType type, int menuItemID, uint64 selectedItemID) {
    try {
        if (!g_initialized.load()) return;
        if (serverConnectionHandlerID == 0 && g_ts3.getCurrentServerConnectionHandlerID) {
            serverConnectionHandlerID = g_ts3.getCurrentServerConnectionHandlerID();
        }
        switch (type) {
            case PLUGIN_MENU_TYPE_CLIENT:
                if (menuItemID == MENU_CLIENT_WATCH) {
                    sendUiAction(serverConnectionHandlerID, "watch_client", static_cast<anyID>(selectedItemID), 0);
                }
                break;
            case PLUGIN_MENU_TYPE_CHANNEL:
                if (menuItemID == MENU_CHANNEL_OPEN_PANEL) {
                    sendUiAction(serverConnectionHandlerID, "open_panel", 0, selectedItemID);
                } else if (menuItemID == MENU_CHANNEL_START_STREAM) {
                    sendUiAction(serverConnectionHandlerID, "start_stream", 0, selectedItemID);
                } else if (menuItemID == MENU_CHANNEL_STOP_STREAM) {
                    sendUiAction(serverConnectionHandlerID, "stop_stream", 0, selectedItemID);
                }
                break;
            case PLUGIN_MENU_TYPE_GLOBAL:
                if (menuItemID == MENU_GLOBAL_OPEN_PANEL) {
                    sendUiAction(serverConnectionHandlerID, "open_panel");
                } else if (menuItemID == MENU_GLOBAL_START_STREAM) {
                    sendUiAction(serverConnectionHandlerID, "start_stream");
                } else if (menuItemID == MENU_GLOBAL_STOP_STREAM) {
                    sendUiAction(serverConnectionHandlerID, "stop_stream");
                } else if (menuItemID == MENU_GLOBAL_REFRESH) {
                    sendUiAction(serverConnectionHandlerID, "refresh_streams");
                } else if (menuItemID == MENU_GLOBAL_SETTINGS) {
                    sendUiAction(serverConnectionHandlerID, "open_settings");
                }
                break;
            default:
                break;
        }
    } catch (...) {
    }
}

PLUGINS_EXPORTDLL void ts3plugin_onHotkeyEvent(const char* keyword) {
    try {
        if (!keyword || !g_initialized.load()) return;
        std::string kw(keyword);
        if (kw == "open_panel" || kw == "start_stream" || kw == "stop_stream") {
            postToMainThread([kw]() {
                uint64 sc = g_ts3.getCurrentServerConnectionHandlerID ? g_ts3.getCurrentServerConnectionHandlerID() : 0;
                sendUiAction(sc, kw);
            });
        }
    } catch (...) {
    }
}

} // extern "C"
