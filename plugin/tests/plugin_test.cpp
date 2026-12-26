#include <Windows.h>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_rare_definitions.h"
#include "ts3_functions.h"

#include "backend_process.h"
#include "json_util.h"
#include "path_util.h"
#include "peer_protocol.h"
#include "pipe_server.h"

#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

static void testJsonUtil() {
    std::string escaped = ts3sb::jsonEscape("hello \"world\"\n\\path\t\x01");
    REQUIRE(escaped == "hello \\\"world\\\"\\n\\\\path\\t\\u0001");

    std::string sample = R"({"type":"state_update","handler_id":42,"stream_p2p":true,"companion_connected":false,"active_streams":[{"id":"abc-1","clid":7,"owner_nick":"Alice \"Pro\"","audio":true},{"id":"abc-2","clid":9,"owner_nick":"Bob","audio":false}]})";
    std::string t;
    uint64_t hid = 0;
    bool p2p = false, conn = true;
    REQUIRE(ts3sb::getJsonString(sample, "type", t) && t == "state_update");
    REQUIRE(ts3sb::getJsonUInt64(sample, "handler_id", hid) && hid == 42);
    REQUIRE(ts3sb::getJsonBool(sample, "stream_p2p", p2p) && p2p == true);
    REQUIRE(ts3sb::getJsonBool(sample, "companion_connected", conn) && conn == false);

    auto arr = ts3sb::getJsonObjectArray(sample, "active_streams");
    REQUIRE(arr.size() == 2);
    std::string id0, nick0, id1;
    bool aud0 = false, aud1 = true;
    REQUIRE(ts3sb::getJsonString(arr[0], "id", id0) && id0 == "abc-1");
    REQUIRE(ts3sb::getJsonString(arr[0], "owner_nick", nick0) && nick0 == "Alice \"Pro\"");
    REQUIRE(ts3sb::getJsonBool(arr[0], "audio", aud0) && aud0 == true);
    REQUIRE(ts3sb::getJsonString(arr[1], "id", id1) && id1 == "abc-2");
    REQUIRE(ts3sb::getJsonBool(arr[1], "audio", aud1) && aud1 == false);
    std::cout << "[PASS] testJsonUtil\n";
}

static HANDLE dialPipeWithRetry(const std::string& name) {
    std::wstring wName = ts3sb::utf8ToWide(name);
    for (int i = 0; i < 50; ++i) {
        HANDLE h = CreateFileW(wName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        Sleep(20);
    }
    return INVALID_HANDLE_VALUE;
}

static void testPipeAuthAndExchange() {
    ts3sb::PipeServer server;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> received;
    bool connected = false;

    REQUIRE(server.start(
        [&](const std::string& line) {
            std::lock_guard<std::mutex> lk(mu);
            received.push_back(line);
            cv.notify_all();
        },
        [&]() {
            std::lock_guard<std::mutex> lk(mu);
            connected = true;
            cv.notify_all();
        },
        []() {}
    ));

    // 1. Wrong token must be rejected.
    {
        HANDLE hBad = dialPipeWithRetry(server.pipeName());
        REQUIRE(hBad != INVALID_HANDLE_VALUE);
        std::string badAuth = "{\"type\":\"auth\",\"token\":\"wrong\"}\n";
        DWORD written = 0;
        REQUIRE(WriteFile(hBad, badAuth.data(), static_cast<DWORD>(badAuth.size()), &written, nullptr) != FALSE);
        Sleep(100);
        REQUIRE(!server.isAuthenticated());
        CloseHandle(hBad);
    }

    // 2. Correct token authenticates and supports bidirectional NDJSON.
    {
        HANDLE hGood = dialPipeWithRetry(server.pipeName());
        REQUIRE(hGood != INVALID_HANDLE_VALUE);
        std::string goodAuth = "{\"type\":\"auth\",\"token\":\"" + server.sessionToken() + "\",\"ui_url\":\"http://127.0.0.1:9999\",\"ui_token\":\"abc\"}\n";
        DWORD written = 0;
        REQUIRE(WriteFile(hGood, goodAuth.data(), static_cast<DWORD>(goodAuth.size()), &written, nullptr) != FALSE);

        {
            std::unique_lock<std::mutex> lk(mu);
            REQUIRE(cv.wait_for(lk, std::chrono::seconds(3), [&]() { return connected; }));
        }
        REQUIRE(server.isAuthenticated());

        server.sendLine("{\"type\":\"ui_action\",\"action\":\"open_panel\"}");
        char buf[512]{};
        DWORD nRead = 0;
        REQUIRE(ReadFile(hGood, buf, sizeof(buf) - 1, &nRead, nullptr) != FALSE && nRead > 0);
        std::string fromServer(buf, nRead);
        REQUIRE(fromServer.find("open_panel") != std::string::npos);

        std::string stateMsg = "{\"type\":\"state_update\",\"stream_p2p\":true}\n";
        REQUIRE(WriteFile(hGood, stateMsg.data(), static_cast<DWORD>(stateMsg.size()), &written, nullptr) != FALSE);
        {
            std::unique_lock<std::mutex> lk(mu);
            REQUIRE(cv.wait_for(lk, std::chrono::seconds(3), [&]() { return received.size() >= 2; }));
        }
        CloseHandle(hGood);
    }

    server.stop();
    std::cout << "[PASS] testPipeAuthAndExchange\n";
}

static void testPeerProtocolUnit() {
    std::string live = ts3sb::formatPeerLiveCmd("88f6e6ae-a15f-46f4", 62, 5, true, "screen", "Display 1 | [b]Test[/b]\n");
    REQUIRE(!live.empty());
    ts3sb::PeerCmd parsed{};
    REQUIRE(ts3sb::parsePeerCmd(live, parsed));
    REQUIRE(parsed.kind == ts3sb::PeerCmdKind::Live);
    REQUIRE(parsed.streamId == "88f6e6ae-a15f-46f4");
    REQUIRE(parsed.companionClid == 62);
    REQUIRE(parsed.channelId == 5);
    REQUIRE(parsed.audio == true);
    REQUIRE(parsed.source == "screen");
    REQUIRE(parsed.name.find('|') == std::string::npos);
    REQUIRE(parsed.name.find('\n') == std::string::npos);

    std::string stop = ts3sb::formatPeerStopCmd("88f6e6ae-a15f-46f4");
    REQUIRE(ts3sb::parsePeerCmd(stop, parsed));
    REQUIRE(parsed.kind == ts3sb::PeerCmdKind::Stop);
    REQUIRE(parsed.streamId == "88f6e6ae-a15f-46f4");

    std::string sync = ts3sb::formatPeerSyncCmd();
    REQUIRE(ts3sb::parsePeerCmd(sync, parsed));
    REQUIRE(parsed.kind == ts3sb::PeerCmdKind::Sync);

    // Reject invalid / hostile payloads.
    REQUIRE(!ts3sb::parsePeerCmd("OTHER|LIVE|abc|1|1|1|screen|x", parsed));
    REQUIRE(!ts3sb::parsePeerCmd("TS3SB1|LIVE|bad id with space|1|1|1|screen|x", parsed));
    REQUIRE(!ts3sb::parsePeerCmd("TS3SB1|STOP|../bad", parsed));
    REQUIRE(!ts3sb::parsePeerCmd("TS3SB1|LIVE|ok-id|notanumber|1|1|screen|x", parsed));
    std::cout << "[PASS] testPeerProtocolUnit\n";
}

static void testPluginDllAbi(const char* dllPath) {
    HMODULE mod = LoadLibraryA(dllPath);
    REQUIRE(mod != nullptr);

    auto fnApiVersion = reinterpret_cast<int(*)()>(GetProcAddress(mod, "ts3plugin_apiVersion"));
    auto fnName = reinterpret_cast<const char*(*)()>(GetProcAddress(mod, "ts3plugin_name"));
    auto fnVersion = reinterpret_cast<const char*(*)()>(GetProcAddress(mod, "ts3plugin_version"));
    auto fnAuthor = reinterpret_cast<const char*(*)()>(GetProcAddress(mod, "ts3plugin_author"));
    auto fnDesc = reinterpret_cast<const char*(*)()>(GetProcAddress(mod, "ts3plugin_description"));
    auto fnOffers = reinterpret_cast<int(*)()>(GetProcAddress(mod, "ts3plugin_offersConfigure"));
    auto fnKeyword = reinterpret_cast<const char*(*)()>(GetProcAddress(mod, "ts3plugin_commandKeyword"));
    auto fnAutoload = reinterpret_cast<int(*)()>(GetProcAddress(mod, "ts3plugin_requestAutoload"));
    auto fnInitMenus = reinterpret_cast<void(*)(struct PluginMenuItem***, char**)>(GetProcAddress(mod, "ts3plugin_initMenus"));
    auto fnFreeMem = reinterpret_cast<void(*)(void*)>(GetProcAddress(mod, "ts3plugin_freeMemory"));
    auto fnOnPluginCmd = GetProcAddress(mod, "ts3plugin_onPluginCommandEvent");
    auto fnOnClientBan = GetProcAddress(mod, "ts3plugin_onClientBanFromServerEvent");

    REQUIRE(fnApiVersion && fnApiVersion() == 26);
    REQUIRE(fnName && std::string(fnName()) == "TS3StreamBridge");
    REQUIRE(fnVersion && std::string(fnVersion()).size() > 0);
    REQUIRE(fnAuthor && std::string(fnAuthor()).size() > 0);
    REQUIRE(fnDesc && std::string(fnDesc()).size() > 0);
    REQUIRE(fnOffers && fnOffers() == 1);
    REQUIRE(fnKeyword && std::string(fnKeyword()) == "ts3streambridge");
    REQUIRE(fnAutoload && fnAutoload() == 1);
    REQUIRE(fnInitMenus != nullptr && fnFreeMem != nullptr);
    REQUIRE(fnOnPluginCmd != nullptr && fnOnClientBan != nullptr);

    struct PluginMenuItem** items = nullptr;
    char* menuIcon = nullptr;
    fnInitMenus(&items, &menuIcon);
    REQUIRE(items != nullptr);
    REQUIRE(menuIcon != nullptr && std::string(menuIcon) == "stream_live.png");
    bool sawClientWatchWithIcon = false;
    for (size_t i = 0; items[i] != nullptr; ++i) {
        if (items[i]->type == PLUGIN_MENU_TYPE_CLIENT && items[i]->id == 1 &&
            std::string(items[i]->icon) == "stream_live.png") {
            sawClientWatchWithIcon = true;
        }
        fnFreeMem(items[i]);
    }
    fnFreeMem(items);
    fnFreeMem(menuIcon);
    REQUIRE(sawClientWatchWithIcon);

    // Verify TS3 3.6 menu icon path resolution strips "_win64" -> <pluginsDir>\ts3streambridge\stream_live.png
    // and that the PNG exists next to the built DLL with valid PNG signature (89 50 4E 47).
    std::string expectedIcon = ts3sb::resolveMenuIconPath(
        "C:\\TS3Client\\plugins\\ts3streambridge_win64.dll", "stream_live.png");
    REQUIRE(expectedIcon == "C:\\TS3Client\\plugins\\ts3streambridge\\stream_live.png");
    std::string builtIcon = ts3sb::resolveMenuIconPath(std::filesystem::absolute(dllPath).string(), "stream_live.png");
    REQUIRE(ts3sb::isRegularFile(builtIcon));
    {
        std::ifstream f(builtIcon, std::ios::binary);
        unsigned char sig[4]{};
        f.read(reinterpret_cast<char*>(sig), 4);
        REQUIRE(f.gcount() == 4 && sig[0] == 0x89 && sig[1] == 0x50 && sig[2] == 0x4E && sig[3] == 0x47);
    }

    FreeLibrary(mod);
    std::cout << "[PASS] testPluginDllAbi (" << dllPath << ", API 26, ts3streambridge\\stream_live.png verified)\n";
}

static void testBackendProcessLiveIntegration(const char* backendExe, const char* host, int port) {
    ts3sb::PipeServer server;
    std::mutex mu;
    std::condition_variable cv;
    bool authed = false;
    bool companionConnected = false;
    std::string uiUrl;

    REQUIRE(server.start(
        [&](const std::string& line) {
            std::string type;
            if (!ts3sb::getJsonString(line, "type", type)) return;
            std::lock_guard<std::mutex> lk(mu);
            if (type == "auth") {
                ts3sb::getJsonString(line, "ui_url", uiUrl);
                authed = true;
                cv.notify_all();
            } else if (type == "state_update") {
                bool cc = false;
                bool p2p = false;
                ts3sb::getJsonBool(line, "companion_connected", cc);
                ts3sb::getJsonBool(line, "stream_p2p", p2p);
                if (cc && p2p) {
                    companionConnected = true;
                    cv.notify_all();
                }
            }
        },
        []() {},
        []() {}
    ));

    ts3sb::BackendProcess proc;
    ts3sb::BackendProcess::LaunchConfig cfg{};
    cfg.exePath = backendExe;
    cfg.workingDir = ".";
    cfg.pipeName = server.pipeName();
    cfg.sessionToken = server.sessionToken();
    cfg.pluginDir = ".";
    char tempBuf[MAX_PATH]{};
    GetTempPathA(MAX_PATH, tempBuf);
    cfg.configDir = std::string(tempBuf) + "ts3streambridge_ipc_test";
    CreateDirectoryA(cfg.configDir.c_str(), nullptr);

    std::string err;
    REQUIRE(proc.start(cfg, err));

    {
        std::unique_lock<std::mutex> lk(mu);
        REQUIRE(cv.wait_for(lk, std::chrono::seconds(8), [&]() { return authed; }));
    }
    REQUIRE(!uiUrl.empty());

    // 1. Default mode is on_demand: server_connected alone must NOT connect Companion (0 idle slots).
    std::string connMsg =
        "{\"type\":\"server_connected\",\"handler_id\":1,\"host\":" + ts3sb::jsonQuote(host) +
        ",\"port\":" + std::to_string(port) +
        ",\"server_password\":\"\",\"server_uid\":\"live-test\",\"server_name\":\"Live TS6\""
        ",\"server_version\":\"6.0.0-beta15.1\",\"capability_extensions\":\"FILETIME,STREAM_P2P\""
        ",\"stream_p2p\":true,\"self_clid\":1,\"self_uid\":\"test\",\"self_nick\":\"IPCTest\""
        ",\"channel_id\":1,\"channel_name\":\"Default Channel\",\"channel_path\":\"Default Channel\""
        ",\"channel_password\":\"\",\"clients\":[]}";
    server.sendLine(connMsg);

    {
        std::unique_lock<std::mutex> lk(mu);
        REQUIRE(!cv.wait_for(lk, std::chrono::milliseconds(600), [&]() { return companionConnected; }));
    }

    // 2. Triggering on-demand refresh_streams connects Companion cleanly to the live TS6 server.
    server.sendLine("{\"type\":\"ui_action\",\"action\":\"refresh_streams\",\"handler_id\":1}");

    {
        std::unique_lock<std::mutex> lk(mu);
        REQUIRE(cv.wait_for(lk, std::chrono::seconds(15), [&]() { return companionConnected; }));
    }

    server.sendLine("{\"type\":\"server_disconnected\",\"handler_id\":1}");
    Sleep(300);
    server.sendLine("{\"type\":\"shutdown\"}");
    proc.stop(4000);
    server.stop();
    std::cout << "[PASS] testBackendProcessLiveIntegration (On-Demand Idle + Live TS6 " << host << ":" << port << ", ui=" << uiUrl << ")\n";
}

static std::mutex g_mockLogMu;
static std::condition_variable g_mockLogCv;
static std::vector<std::string> g_mockLogs;

static unsigned int mockLogMessage(const char* logMessage, enum LogLevel /*severity*/, const char* /*channel*/, uint64 /*logID*/) {
    if (logMessage) {
        std::lock_guard<std::mutex> lk(g_mockLogMu);
        g_mockLogs.emplace_back(logMessage);
        g_mockLogCv.notify_all();
    }
    return 0;
}

static void mockEmptyPluginPath(char* path, size_t maxLen, const char* /*pluginID*/) {
    if (path && maxLen > 0) path[0] = '\0';
}

static void mockEmptyConfigPath(char* path, size_t maxLen) {
    if (path && maxLen > 0) path[0] = '\0';
}

struct ScopedCwd {
    std::wstring prev;
    explicit ScopedCwd(const wchar_t* next) {
        DWORD need = GetCurrentDirectoryW(0, nullptr);
        if (need > 0) {
            prev.resize(need);
            DWORD got = GetCurrentDirectoryW(need, prev.data());
            prev.resize(got);
        }
        SetCurrentDirectoryW(next);
    }
    ~ScopedCwd() {
        if (!prev.empty()) {
            SetCurrentDirectoryW(prev.c_str());
        }
    }
};

static void testPathResolutionUnit() {
    namespace fs = std::filesystem;

    // 1. GetModuleFileNameW must return an absolute path independent of CWD.
    {
        ScopedCwd cwd(L"C:\\");
        std::string selfPath = ts3sb::getModuleFilePath(reinterpret_cast<const void*>(&testPathResolutionUnit));
        REQUIRE(ts3sb::isAbsolutePath(selfPath));
        REQUIRE(ts3sb::endsWithCaseInsensitive(selfPath, ".exe"));
        REQUIRE(ts3sb::isRegularFile(selfPath));
    }

    // 2. resolveBackendExePath must anchor to DLL path even when ts3ReportedPluginDir is empty and CWD is C:\.
    fs::path tmpRoot = fs::temp_directory_path() / ("ts3streambridge_path_unit_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::path pluginsDir = tmpRoot / "plugins";
    fs::path subDir = pluginsDir / "ts3streambridge_win64";
    fs::create_directories(subDir);

    fs::path fakeDll = pluginsDir / "ts3streambridge_win64.dll";
    fs::path fakeBackend = subDir / "ts3streambridge-backend.exe";
    { std::ofstream f(fakeDll); f << "dll"; }
    { std::ofstream f(fakeBackend); f << "exe"; }

    {
        ScopedCwd cwd(L"C:\\");
        std::string resolved = ts3sb::resolveBackendExePath(fakeDll.u8string(), "");
        REQUIRE(ts3sb::isAbsolutePath(resolved));
        REQUIRE(ts3sb::equalsPathCaseInsensitive(resolved, fakeBackend.u8string()));

        // Empty ts3ReportedPluginDir and non-existent backend must STILL produce an absolute path, never "\ts3streambridge_win64\...".
        fs::remove(fakeBackend);
        std::string missing = ts3sb::resolveBackendExePath(fakeDll.u8string(), "");
        REQUIRE(ts3sb::isAbsolutePath(missing));
        REQUIRE(missing.rfind("\\ts3streambridge_win64\\", 0) != 0);
        REQUIRE(ts3sb::equalsPathCaseInsensitive(missing, fakeBackend.u8string()));

        // Config dir fallback when getConfigPath returns empty must also stay absolute.
        std::string cfgDir = ts3sb::resolveConfigDir("", pluginsDir.u8string());
        REQUIRE(ts3sb::isAbsolutePath(cfgDir));
        REQUIRE(ts3sb::equalsPathCaseInsensitive(cfgDir, (tmpRoot / "ts3streambridge").u8string()));
    }

    fs::remove_all(tmpRoot, ec);
    std::cout << "[PASS] testPathResolutionUnit\n";
}

// Regression test for real TS3 3.6.2 load sequence:
// - CWD is C:\ (unrelated to plugins folder)
// - getPluginPath() and getConfigPath() return empty strings
// - ts3plugin_registerPluginID() is called BEFORE ts3plugin_init()
// Verifies ts3streambridge_win64.dll locates ts3streambridge-backend.exe via GetModuleFileNameW and starts it cleanly.
static void testPluginDllBackendResolutionRegression(const char* dllPath, const char* optionalBackendExe) {
    namespace fs = std::filesystem;

    fs::path srcDll = fs::absolute(fs::path(dllPath));
    fs::path srcBackend;
    if (optionalBackendExe && optionalBackendExe[0] != '\0') {
        srcBackend = fs::absolute(fs::path(optionalBackendExe));
    } else {
        fs::path sibling = srcDll.parent_path().parent_path() / "backend" / "ts3streambridge-backend.exe";
        if (fs::is_regular_file(sibling)) {
            srcBackend = sibling;
        }
    }

    fs::path tmpRoot = fs::temp_directory_path() / ("ts3streambridge_dll_reg_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::path pluginsDir = tmpRoot / "plugins";
    fs::path subDir = pluginsDir / "ts3streambridge_win64";
    fs::create_directories(subDir);

    fs::path copiedDll = pluginsDir / "ts3streambridge_win64.dll";
    fs::copy_file(srcDll, copiedDll, fs::copy_options::overwrite_existing);

    bool hasRealBackend = !srcBackend.empty() && fs::is_regular_file(srcBackend);
    fs::path copiedBackend = subDir / "ts3streambridge-backend.exe";
    if (hasRealBackend) {
        fs::copy_file(srcBackend, copiedBackend, fs::copy_options::overwrite_existing);
    }

    {
        std::lock_guard<std::mutex> lk(g_mockLogMu);
        g_mockLogs.clear();
    }

    {
        ScopedCwd cwd(L"C:\\");
        HMODULE mod = LoadLibraryW(copiedDll.wstring().c_str());
        REQUIRE(mod != nullptr);

        auto fnSetFuncs = reinterpret_cast<void(*)(const struct TS3Functions)>(GetProcAddress(mod, "ts3plugin_setFunctionPointers"));
        auto fnRegId = reinterpret_cast<void(*)(const char*)>(GetProcAddress(mod, "ts3plugin_registerPluginID"));
        auto fnInit = reinterpret_cast<int(*)()>(GetProcAddress(mod, "ts3plugin_init"));
        auto fnShutdown = reinterpret_cast<void(*)()>(GetProcAddress(mod, "ts3plugin_shutdown"));
        REQUIRE(fnSetFuncs && fnRegId && fnInit && fnShutdown);

        struct TS3Functions funcs{};
        funcs.logMessage = &mockLogMessage;
        funcs.getPluginPath = &mockEmptyPluginPath;
        funcs.getConfigPath = &mockEmptyConfigPath;

        fnSetFuncs(funcs);
        // Mirror observed TS3 3.6.2 startup order: registerPluginID BEFORE init, with empty getPluginPath.
        fnRegId("ts3streambridge-regression-id");
        REQUIRE(fnInit() == 0);

        if (hasRealBackend) {
            std::unique_lock<std::mutex> lk(g_mockLogMu);
            bool authed = g_mockLogCv.wait_for(lk, std::chrono::seconds(6), [&]() {
                for (const auto& m : g_mockLogs) {
                    if (m.find("Backend authenticated.") != std::string::npos) return true;
                }
                return false;
            });
            REQUIRE(authed);
        }

        fnShutdown();
        FreeLibrary(mod);
    }

    std::string expectedBackend = ts3sb::normalizePath(copiedBackend.u8string());
    bool sawExpectedPath = false;
    {
        std::lock_guard<std::mutex> lk(g_mockLogMu);
        for (const auto& m : g_mockLogs) {
            REQUIRE(m.find("not found: \\ts3streambridge_win64\\") == std::string::npos);
            if (hasRealBackend) {
                REQUIRE(m.find("Backend executable not found") == std::string::npos);
                if (m.find("Started TS3StreamBridge backend: ") != std::string::npos &&
                    m.find(expectedBackend) != std::string::npos) {
                    sawExpectedPath = true;
                }
            } else {
                if (m.find(expectedBackend) != std::string::npos) {
                    sawExpectedPath = true;
                }
            }
        }
    }
    REQUIRE(sawExpectedPath);

    // Retry cleanup briefly in case backend file handle is still closing.
    for (int i = 0; i < 10; ++i) {
        fs::remove_all(tmpRoot, ec);
        if (!ec) break;
        Sleep(100);
    }
    std::cout << "[PASS] testPluginDllBackendResolutionRegression (real_backend=" << (hasRealBackend ? "true" : "false") << ")\n";
}

static std::atomic<DWORD> g_strictUiThreadId{0};
static std::atomic<int> g_offThreadUiViolations{0};
static std::atomic<int> g_requestInfoUpdateCalls{0};
static std::atomic<int> g_printMessageCalls{0};
static std::atomic<int> g_publicChatCalls{0};
static std::atomic<int> g_pluginCmdCalls{0};
static std::atomic<int> g_simConnStatus{STATUS_DISCONNECTED};
static std::string g_simTargetHost = "127.0.0.1";
static unsigned short g_simTargetPort = 1;

static void assertOnUiThread(const char* apiName) {
    DWORD cur = GetCurrentThreadId();
    DWORD want = g_strictUiThreadId.load();
    if (want != 0 && cur != want) {
        g_offThreadUiViolations.fetch_add(1);
        std::cerr << "[UI-THREAD VIOLATION] " << apiName << " called on TID=" << cur
                  << " expected main GUI TID=" << want << "\n";
    }
}

static char* dupStr(const char* s) {
    size_t len = std::strlen(s) + 1;
    char* p = static_cast<char*>(std::malloc(len));
    std::memcpy(p, s, len);
    return p;
}

static unsigned int mockFreeMemory(void* p) {
    std::free(p);
    return ERROR_ok;
}

static unsigned int mockRequestInfoUpdate(uint64 /*scHandlerID*/, enum PluginItemType /*itemType*/, uint64 /*itemID*/) {
    assertOnUiThread("requestInfoUpdate");
    g_requestInfoUpdateCalls.fetch_add(1);
    return ERROR_ok;
}

static void mockPrintMessage(uint64 /*scHandlerID*/, const char* /*message*/, enum PluginMessageTarget /*target*/) {
    assertOnUiThread("printMessage");
    g_printMessageCalls.fetch_add(1);
}

static void mockPrintMessageToCurrentTab(const char* /*message*/) {
    assertOnUiThread("printMessageToCurrentTab");
    g_printMessageCalls.fetch_add(1);
}

static unsigned int mockForbiddenPublicChat(uint64 /*scHandlerID*/, const char* /*message*/, uint64 /*target*/, const char* /*returnCode*/) {
    g_publicChatCalls.fetch_add(1);
    return ERROR_ok;
}

static unsigned int mockForbiddenPublicServerChat(uint64 /*scHandlerID*/, const char* /*message*/, const char* /*returnCode*/) {
    g_publicChatCalls.fetch_add(1);
    return ERROR_ok;
}

static void mockSendPluginCommand(uint64 /*scHandlerID*/, const char* /*pluginID*/, const char* /*command*/, int /*targetMode*/, const anyID* /*targetIDs*/, const char* /*returnCode*/) {
    assertOnUiThread("sendPluginCommand");
    g_pluginCmdCalls.fetch_add(1);
}

static unsigned int mockGetServerConnectionHandlerList(uint64** result) {
    assertOnUiThread("getServerConnectionHandlerList");
    auto* arr = static_cast<uint64*>(std::malloc(sizeof(uint64) * 2));
    arr[0] = 1;
    arr[1] = 0;
    *result = arr;
    return ERROR_ok;
}

static uint64 mockGetCurrentServerConnectionHandlerID() {
    assertOnUiThread("getCurrentServerConnectionHandlerID");
    return 1;
}

static unsigned int mockGetConnectionStatus(uint64 scHandlerID, int* result) {
    if (scHandlerID == 1 && result) {
        *result = g_simConnStatus.load();
        return ERROR_ok;
    }
    return ERROR_not_connected;
}

static unsigned int mockGetServerConnectInfo(uint64 scHandlerID, char* host, unsigned short* port, char* password, size_t maxLen) {
    assertOnUiThread("getServerConnectInfo");
    if (scHandlerID != 1 || g_simConnStatus.load() != STATUS_CONNECTION_ESTABLISHED) return 1;
    strncpy_s(host, maxLen, g_simTargetHost.c_str(), _TRUNCATE);
    if (port) *port = g_simTargetPort;
    if (password && maxLen > 0) password[0] = '\0';
    return 0;
}

static unsigned int mockGetServerVariableAsString(uint64 scHandlerID, size_t flag, char** result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    switch (flag) {
        case VIRTUALSERVER_UNIQUE_IDENTIFIER: *result = dupStr("sim-ts6-uid"); return ERROR_ok;
        case VIRTUALSERVER_NAME: *result = dupStr("Simulated TS6 Server"); return ERROR_ok;
        case VIRTUALSERVER_VERSION: *result = dupStr("6.0.0-beta15.1"); return ERROR_ok;
        case VIRTUALSERVER_CAPABILITY_EXTENSIONS: *result = dupStr("FILETIME STREAM_P2P"); return ERROR_ok;
        default: *result = dupStr(""); return ERROR_ok;
    }
}

static unsigned int mockGetClientID(uint64 scHandlerID, anyID* result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    *result = 7;
    return ERROR_ok;
}

static unsigned int mockGetClientSelfVariableAsString(uint64 scHandlerID, size_t flag, char** result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    if (flag == CLIENT_UNIQUE_IDENTIFIER) *result = dupStr("self-uid-1");
    else if (flag == CLIENT_NICKNAME) *result = dupStr("TestUser");
    else *result = dupStr("");
    return ERROR_ok;
}

static unsigned int mockGetChannelOfClient(uint64 scHandlerID, anyID /*clientID*/, uint64* result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    *result = 1;
    return ERROR_ok;
}

static unsigned int mockGetChannelVariableAsString(uint64 scHandlerID, uint64 /*channelID*/, size_t flag, char** result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    if (flag == CHANNEL_NAME) *result = dupStr("Default Channel");
    else *result = dupStr("");
    return ERROR_ok;
}

static unsigned int mockGetChannelConnectInfo(uint64 scHandlerID, uint64 /*channelID*/, char* path, char* password, size_t maxLen) {
    assertOnUiThread("getChannelConnectInfo");
    if (scHandlerID != 1) return 1;
    strncpy_s(path, maxLen, "Default Channel", _TRUNCATE);
    if (password && maxLen > 0) password[0] = '\0';
    return 0;
}

static unsigned int mockGetClientList(uint64 scHandlerID, anyID** result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    auto* arr = static_cast<anyID*>(std::malloc(sizeof(anyID) * 3));
    arr[0] = 7;
    arr[1] = 8;
    arr[2] = 0;
    *result = arr;
    return ERROR_ok;
}

static unsigned int mockGetClientVariableAsString(uint64 scHandlerID, anyID clientID, size_t flag, char** result) {
    if (scHandlerID != 1 || !result) return ERROR_not_connected;
    if (flag == CLIENT_UNIQUE_IDENTIFIER) {
        *result = dupStr(clientID == 7 ? "self-uid-1" : "peer-uid-2");
    } else if (flag == CLIENT_NICKNAME) {
        *result = dupStr(clientID == 7 ? "TestUser" : "TS6Streamer");
    } else {
        *result = dupStr("");
    }
    return ERROR_ok;
}

static void pumpWin32MessagesMs(DWORD ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

// Regression test reproducing the exact TS3 3.6.2 connect crash (0xC0000005 in Qt5Gui.dll):
// Verifies that connecting to a TS6 STREAM_P2P server, receiving state_update/notify_user from
// ts3streambridge-backend.exe, handling channel/client events, and querying infoData ALL marshal
// Qt-backed TS3Functions strictly onto TS3's main GUI thread without disabling requestInfoUpdate.
static void testPluginTs6ConnectSequenceRegression(const char* dllPath, const char* optionalBackendExe,
                                                   const char* targetHost, unsigned short targetPort) {
    namespace fs = std::filesystem;

    fs::path srcDll = fs::absolute(fs::path(dllPath));
    fs::path srcBackend;
    if (optionalBackendExe && optionalBackendExe[0] != '\0') {
        srcBackend = fs::absolute(fs::path(optionalBackendExe));
    } else {
        fs::path sibling = srcDll.parent_path().parent_path() / "backend" / "ts3streambridge-backend.exe";
        if (fs::is_regular_file(sibling)) srcBackend = sibling;
    }
    if (srcBackend.empty() || !fs::is_regular_file(srcBackend)) {
        std::cout << "[SKIP] testPluginTs6ConnectSequenceRegression (backend exe not built yet)\n";
        return;
    }

    fs::path tmpRoot = fs::temp_directory_path() / ("ts3streambridge_conn_reg_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::path pluginsDir = tmpRoot / "plugins";
    fs::path subDir = pluginsDir / "ts3streambridge_win64";
    fs::create_directories(subDir);
    fs::path copiedDll = pluginsDir / "ts3streambridge_win64.dll";
    fs::path copiedBackend = subDir / "ts3streambridge-backend.exe";
    fs::copy_file(srcDll, copiedDll, fs::copy_options::overwrite_existing);
    fs::copy_file(srcBackend, copiedBackend, fs::copy_options::overwrite_existing);

    g_strictUiThreadId.store(GetCurrentThreadId());
    g_offThreadUiViolations.store(0);
    g_requestInfoUpdateCalls.store(0);
    g_printMessageCalls.store(0);
    g_publicChatCalls.store(0);
    g_pluginCmdCalls.store(0);
    g_simConnStatus.store(STATUS_DISCONNECTED);
    g_simTargetHost = targetHost ? targetHost : "127.0.0.1";
    g_simTargetPort = targetPort > 0 ? targetPort : 1;
    {
        std::lock_guard<std::mutex> lk(g_mockLogMu);
        g_mockLogs.clear();
    }

    HMODULE mod = LoadLibraryW(copiedDll.wstring().c_str());
    REQUIRE(mod != nullptr);

    auto fnSetFuncs = reinterpret_cast<void(*)(const struct TS3Functions)>(GetProcAddress(mod, "ts3plugin_setFunctionPointers"));
    auto fnRegId = reinterpret_cast<void(*)(const char*)>(GetProcAddress(mod, "ts3plugin_registerPluginID"));
    auto fnInit = reinterpret_cast<int(*)()>(GetProcAddress(mod, "ts3plugin_init"));
    auto fnShutdown = reinterpret_cast<void(*)()>(GetProcAddress(mod, "ts3plugin_shutdown"));
    auto fnOnConn = reinterpret_cast<void(*)(uint64, int, unsigned int)>(GetProcAddress(mod, "ts3plugin_onConnectStatusChangeEvent"));
    auto fnOnCurChanged = reinterpret_cast<void(*)(uint64)>(GetProcAddress(mod, "ts3plugin_currentServerConnectionChanged"));
    auto fnOnClientMove = reinterpret_cast<void(*)(uint64, anyID, uint64, uint64, int, const char*)>(GetProcAddress(mod, "ts3plugin_onClientMoveEvent"));
    auto fnOnClientSub = reinterpret_cast<void(*)(uint64, anyID, uint64, uint64, int)>(GetProcAddress(mod, "ts3plugin_onClientMoveSubscriptionEvent"));
    auto fnInfoData = reinterpret_cast<void(*)(uint64, uint64, enum PluginItemType, char**)>(GetProcAddress(mod, "ts3plugin_infoData"));
    auto fnFreeMem = reinterpret_cast<void(*)(void*)>(GetProcAddress(mod, "ts3plugin_freeMemory"));
    auto fnProcCmd = reinterpret_cast<int(*)(uint64, const char*)>(GetProcAddress(mod, "ts3plugin_processCommand"));
    REQUIRE(fnSetFuncs && fnRegId && fnInit && fnShutdown && fnOnConn && fnOnCurChanged &&
            fnOnClientMove && fnOnClientSub && fnInfoData && fnFreeMem && fnProcCmd);

    struct TS3Functions funcs{};
    funcs.freeMemory = &mockFreeMemory;
    funcs.logMessage = &mockLogMessage;
    funcs.getPluginPath = &mockEmptyPluginPath;
    funcs.getConfigPath = &mockEmptyConfigPath;
    funcs.requestInfoUpdate = &mockRequestInfoUpdate;
    funcs.printMessage = &mockPrintMessage;
    funcs.printMessageToCurrentTab = &mockPrintMessageToCurrentTab;
    funcs.requestSendChannelTextMsg = &mockForbiddenPublicChat;
    funcs.requestSendServerTextMsg = &mockForbiddenPublicServerChat;
    funcs.sendPluginCommand = &mockSendPluginCommand;
    funcs.getServerConnectionHandlerList = &mockGetServerConnectionHandlerList;
    funcs.getCurrentServerConnectionHandlerID = &mockGetCurrentServerConnectionHandlerID;
    funcs.getConnectionStatus = &mockGetConnectionStatus;
    funcs.getServerConnectInfo = &mockGetServerConnectInfo;
    funcs.getServerVariableAsString = &mockGetServerVariableAsString;
    funcs.getClientID = &mockGetClientID;
    funcs.getClientSelfVariableAsString = &mockGetClientSelfVariableAsString;
    funcs.getChannelOfClient = &mockGetChannelOfClient;
    funcs.getChannelVariableAsString = &mockGetChannelVariableAsString;
    funcs.getChannelConnectInfo = &mockGetChannelConnectInfo;
    funcs.getClientList = &mockGetClientList;
    funcs.getClientVariableAsString = &mockGetClientVariableAsString;

    fnSetFuncs(funcs);
    fnRegId("ts6-connect-sim");
    REQUIRE(fnInit() == 0);

    // Wait for backend authentication while pumping TS3's Win32 main-thread message loop.
    auto authDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    bool authed = false;
    while (std::chrono::steady_clock::now() < authDeadline) {
        pumpWin32MessagesMs(30);
        std::lock_guard<std::mutex> lk(g_mockLogMu);
        for (const auto& m : g_mockLogs) {
            if (m.find("Backend authenticated.") != std::string::npos) {
                authed = true;
                break;
            }
        }
        if (authed) break;
    }
    REQUIRE(authed);

    // Replay real TS3 connect sequence (Connecting -> Connected -> Establishing -> Established).
    g_simConnStatus.store(STATUS_CONNECTING);
    fnOnConn(1, STATUS_CONNECTING, 0);
    g_simConnStatus.store(STATUS_CONNECTED);
    fnOnConn(1, STATUS_CONNECTED, 0);
    g_simConnStatus.store(STATUS_CONNECTION_ESTABLISHING);
    fnOnConn(1, STATUS_CONNECTION_ESTABLISHING, 0);
    g_simConnStatus.store(STATUS_CONNECTION_ESTABLISHED);
    fnOnConn(1, STATUS_CONNECTION_ESTABLISHED, 0);
    fnOnCurChanged(1);
    fnOnClientMove(1, 7, 0, 1, ENTER_VISIBILITY, "");
    fnOnClientSub(1, 8, 0, 1, ENTER_VISIBILITY);

    // Also test cross-thread callback safety + burst >128 subscription flood (must never overflow or starve requestInfoUpdate).
    std::thread bgEvent([&]() {
        for (int i = 0; i < 200; ++i) {
            fnOnClientSub(1, static_cast<anyID>(10 + (i % 50)), 0, 1, ENTER_VISIBILITY);
        }
        fnOnClientMove(1, 7, 1, 2, RETAIN_VISIBILITY, "");
    });
    bgEvent.join();

    // Pump main-thread messages so PipeServer state_update/notify_user dispatches execute on main GUI thread.
    auto updateDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < updateDeadline) {
        pumpWin32MessagesMs(40);
        if (g_requestInfoUpdateCalls.load() > 0) break;
    }
    pumpWin32MessagesMs(300);

    // Critical assertions: requestInfoUpdate MUST be invoked AND zero off-thread UI violations allowed!
    REQUIRE(g_requestInfoUpdateCalls.load() >= 1);
    REQUIRE(g_offThreadUiViolations.load() == 0);

    // Verify infoData reflects TS6 Streaming on-demand standby state cleanly.
    char* info = nullptr;
    fnInfoData(1, 0, PLUGIN_SERVER, &info);
    REQUIRE(info != nullptr);
    std::string infoStr(info);
    fnFreeMem(info);
    REQUIRE(infoStr.find("TS6 Streaming") != std::string::npos);
    REQUIRE(infoStr.find("Standby (on-demand)") != std::string::npos);

    // Verify /ts3streambridge status command runs cleanly on UI thread.
    REQUIRE(fnProcCmd(1, "status") == 0);
    pumpWin32MessagesMs(100);
    REQUIRE(g_printMessageCalls.load() >= 1);
    REQUIRE(g_offThreadUiViolations.load() == 0);

    // Verify zero-slot TS3<->TS3 discovery via ts3plugin_onPluginCommandEvent + real-user infoData
    // + local-only start/stop notifications + anti-spoof STOP check.
    auto fnOnPluginCmd = reinterpret_cast<void(*)(uint64, const char*, const char*, anyID, const char*, const char*)>(
        GetProcAddress(mod, "ts3plugin_onPluginCommandEvent"));
    REQUIRE(fnOnPluginCmd != nullptr);

    int msgsBeforePeer = g_printMessageCalls.load();
    fnOnPluginCmd(1, "TS3StreamBridge", "TS3SB1|LIVE|peer-stream-42|62|1|1|screen|GameCapture", 9, "Alice", "uid-alice");
    pumpWin32MessagesMs(150);

    // Real user CLID 9 (not Companion 62) must immediately show "Streaming live" in infoData at 0 slots!
    char* clientInfo = nullptr;
    fnInfoData(1, 9, PLUGIN_CLIENT, &clientInfo);
    REQUIRE(clientInfo != nullptr);
    std::string clientInfoStr(clientInfo);
    fnFreeMem(clientInfo);
    REQUIRE(clientInfoStr.find("Streaming live") != std::string::npos);
    REQUIRE(clientInfoStr.find("GameCapture") != std::string::npos);
    REQUIRE(g_printMessageCalls.load() > msgsBeforePeer);
    REQUIRE(g_offThreadUiViolations.load() == 0);

    // Hostile STOP from another client (CLID 15 != 9) must be ignored.
    fnOnPluginCmd(1, "TS3StreamBridge", "TS3SB1|STOP|peer-stream-42", 15, "Spoofer", "uid-spoofer");
    pumpWin32MessagesMs(100);
    clientInfo = nullptr;
    fnInfoData(1, 9, PLUGIN_CLIENT, &clientInfo);
    REQUIRE(clientInfo != nullptr);
    fnFreeMem(clientInfo);

    // Authenticated STOP from real user CLID 9 clears infoData and prints local stop notice.
    int msgsBeforeStop = g_printMessageCalls.load();
    fnOnPluginCmd(1, "TS3StreamBridge", "TS3SB1|STOP|peer-stream-42", 9, "Alice", "uid-alice");
    pumpWin32MessagesMs(150);
    clientInfo = nullptr;
    fnInfoData(1, 9, PLUGIN_CLIENT, &clientInfo);
    REQUIRE(clientInfo == nullptr);
    REQUIRE(g_printMessageCalls.load() > msgsBeforeStop);
    REQUIRE(g_offThreadUiViolations.load() == 0);

    // Toggle local notifications off via /ts3streambridge notifications off -> no local notice on next LIVE.
    REQUIRE(fnProcCmd(1, "notifications off") == 0);
    pumpWin32MessagesMs(350);
    int msgsWhileMuted = g_printMessageCalls.load();
    fnOnPluginCmd(1, "TS3StreamBridge", "TS3SB1|LIVE|peer-stream-99|64|1|0|window|SilentTest", 9, "Alice", "uid-alice");
    pumpWin32MessagesMs(150);
    REQUIRE(g_printMessageCalls.load() == msgsWhileMuted);
    fnOnPluginCmd(1, "TS3StreamBridge", "TS3SB1|STOP|peer-stream-99", 9, "Alice", "uid-alice");
    pumpWin32MessagesMs(150);
    REQUIRE(g_printMessageCalls.load() == msgsWhileMuted);
    REQUIRE(g_publicChatCalls.load() == 0);
    REQUIRE(g_pluginCmdCalls.load() >= 1);

    // Replay disconnect + clean shutdown.
    g_simConnStatus.store(STATUS_DISCONNECTED);
    fnOnConn(1, STATUS_DISCONNECTED, 0);
    pumpWin32MessagesMs(200);
    fnShutdown();
    FreeLibrary(mod);
    REQUIRE(g_offThreadUiViolations.load() == 0);

    for (int i = 0; i < 10; ++i) {
        fs::remove_all(tmpRoot, ec);
        if (!ec) break;
        Sleep(100);
    }
    std::cout << "[PASS] testPluginTs6ConnectSequenceRegression (requestInfoUpdate="
              << g_requestInfoUpdateCalls.load() << ", off_thread_violations=0)\n";
}

int main(int argc, char** argv) {
    testJsonUtil();
    testPathResolutionUnit();
    testPeerProtocolUnit();
    testPipeAuthAndExchange();
    if (argc > 1) {
        testPluginDllAbi(argv[1]);
        testPluginDllBackendResolutionRegression(argv[1], argc > 2 ? argv[2] : nullptr);
        const char* simHost = argc > 3 ? argv[3] : "127.0.0.1";
        unsigned short simPort = static_cast<unsigned short>(argc > 4 ? std::atoi(argv[4]) : 1);
        testPluginTs6ConnectSequenceRegression(argv[1], argc > 2 ? argv[2] : nullptr, simHost, simPort);
    }
    if (argc > 3) {
        testBackendProcessLiveIntegration(argv[1 + 1], argv[3], argc > 4 ? std::atoi(argv[4]) : 9987);
    }
    std::cout << "ALL C++ PLUGIN TESTS PASSED\n";
    return 0;
}
