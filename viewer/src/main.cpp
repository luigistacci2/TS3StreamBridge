/*
 * TS3StreamBridge Viewer — Native Win32 + Microsoft Edge WebView2 Host
 * Lightweight hardware-accelerated WebRTC stream viewer and control panel.
 */

#include <Windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

namespace {

using Microsoft::WRL::ComPtr;

// Explicit COM callback wrappers for WebView2 async/event interfaces.
template <typename Fn>
class EnvCompletedHandler final : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    explicit EnvCompletedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT res, ICoreWebView2Environment* env) override { return fn_(res, env); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class ControllerCompletedHandler final : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    explicit ControllerCompletedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT res, ICoreWebView2Controller* ctrl) override { return fn_(res, ctrl); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class FullscreenChangedHandler final : public ICoreWebView2ContainsFullScreenElementChangedEventHandler {
public:
    explicit FullscreenChangedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2ContainsFullScreenElementChangedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, IUnknown* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class WebMessageHandler final : public ICoreWebView2WebMessageReceivedEventHandler {
public:
    explicit WebMessageHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2WebMessageReceivedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class PermissionHandler final : public ICoreWebView2PermissionRequestedEventHandler {
public:
    explicit PermissionHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2PermissionRequestedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2PermissionRequestedEventArgs* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class TitleChangedHandler final : public ICoreWebView2DocumentTitleChangedEventHandler {
public:
    explicit TitleChangedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2DocumentTitleChangedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, IUnknown* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class NavigationCompletedHandler final : public ICoreWebView2NavigationCompletedEventHandler {
public:
    explicit NavigationCompletedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NavigationCompletedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class ProcessFailedHandler final : public ICoreWebView2ProcessFailedEventHandler {
public:
    explicit ProcessFailedHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2ProcessFailedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) override { return fn_(sender, args); }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

template <typename Fn>
class AcceleratorKeyHandler final : public ICoreWebView2AcceleratorKeyPressedEventHandler {
public:
    explicit AcceleratorKeyHandler(Fn fn) : fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2AcceleratorKeyPressedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2Controller* sender, ICoreWebView2AcceleratorKeyPressedEventArgs* args) override {
        return fn_(sender, args);
    }
private:
    std::atomic<ULONG> refs_{1};
    Fn fn_;
};

constexpr wchar_t kWindowClass[] = L"TS3StreamBridgeViewerWindow";
constexpr DWORD kMsgNavigate = WM_APP + 1;

HWND g_hwnd = nullptr;
ICoreWebView2Environment* g_env = nullptr;
ICoreWebView2Controller* g_controller = nullptr;
ICoreWebView2* g_webview = nullptr;
std::wstring g_initialUrl;
std::wstring g_pinnedOrigin; // e.g. "http://127.0.0.1:54321/"
std::wstring g_overrideUserDataDir;
std::wstring g_logFilePath;
std::wstring g_runtimeVersion;
std::wstring g_activeUserDataDir;
bool g_noDialog = false;
bool g_startHidden = false;
bool g_isolated = false;
bool g_destroyed = false;
bool g_isFullscreen = false;
WINDOWPLACEMENT g_prevPlacement{sizeof(WINDOWPLACEMENT)};
DWORD g_prevStyle = 0;
std::mutex g_logMu;

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring formatHResult(HRESULT hr) {
    wchar_t hexBuf[32]{};
    swprintf_s(hexBuf, L"0x%08lX", static_cast<unsigned long>(hr));

    LPWSTR msgBuf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD len = FormatMessageW(flags, nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                               reinterpret_cast<LPWSTR>(&msgBuf), 0, nullptr);
    std::wstring desc;
    if (len > 0 && msgBuf) {
        desc.assign(msgBuf, len);
        while (!desc.empty() && (desc.back() == L'\r' || desc.back() == L'\n' || desc.back() == L' ')) {
            desc.pop_back();
        }
        LocalFree(msgBuf);
    }
    if (desc.empty()) {
        return hexBuf;
    }
    return std::wstring(hexBuf) + L" (" + desc + L")";
}

std::wstring getLocalAppDataBase() {
    PWSTR localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData && localAppData[0] != L'\0') {
        std::wstring base(localAppData);
        CoTaskMemFree(localAppData);
        return base;
    }
    if (localAppData) CoTaskMemFree(localAppData);

    wchar_t tmpBuf[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmpBuf);
    if (n > 0 && n < MAX_PATH) {
        std::wstring base(tmpBuf, n);
        while (base.size() > 3 && (base.back() == L'\\' || base.back() == L'/')) {
            base.pop_back();
        }
        return base;
    }
    return {};
}

void initLogPath() {
    if (g_logFilePath.empty()) {
        std::wstring base = getLocalAppDataBase();
        if (!base.empty()) {
            std::wstring dir = base + L"\\TS3StreamBridge";
            SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            g_logFilePath = dir + L"\\viewer.log";
        }
    }
}

void logLine(const std::wstring& msg) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t ts[64]{};
    swprintf_s(ts, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [pid=%lu] ",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
               static_cast<unsigned long>(GetCurrentProcessId()));
    std::wstring full = std::wstring(ts) + msg + L"\n";

    OutputDebugStringW(full.c_str());

    std::lock_guard<std::mutex> lk(g_logMu);
    if (!g_logFilePath.empty()) {
        std::ofstream ofs(g_logFilePath, std::ios::out | std::ios::app | std::ios::binary);
        if (ofs) {
            std::string utf8 = wideToUtf8(full);
            ofs.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
            ofs.flush();
        }
    }
}

void reportFatalInitError(HWND hwnd, const std::wstring& stage, HRESULT hr) {
    std::wstring hrText = formatHResult(hr);
    logLine(L"ERROR stage=" + stage + L" hr=" + hrText +
            L" runtime=" + (g_runtimeVersion.empty() ? L"(none)" : g_runtimeVersion) +
            L" udf=" + (g_activeUserDataDir.empty() ? L"(none)" : g_activeUserDataDir));

    if (!g_noDialog) {
        std::wstring body =
            L"WebView2 initialization failed.\n\n"
            L"Stage: " + stage + L"\n"
            L"HRESULT: " + hrText + L"\n"
            L"Runtime: " + (g_runtimeVersion.empty() ? L"Not detected" : g_runtimeVersion) + L"\n"
            L"UserDataFolder: " + (g_activeUserDataDir.empty() ? L"(unresolved)" : g_activeUserDataDir) + L"\n"
            L"Log: " + (g_logFilePath.empty() ? L"(none)" : g_logFilePath);
        MessageBoxW(hwnd, body.c_str(), L"TS3StreamBridge Viewer", MB_ICONERROR);
    }
    PostQuitMessage(1);
}

// Strict loopback URL validator: only accepts http://127.0.0.1:<digits>/... with no '@' userinfo.
bool extractLoopbackOrigin(const std::wstring& url, std::wstring& outOrigin) {
    const std::wstring prefix = L"http://127.0.0.1:";
    if (url.rfind(prefix, 0) != 0) return false;
    size_t portStart = prefix.size();
    size_t pos = portStart;
    while (pos < url.size() && url[pos] >= L'0' && url[pos] <= L'9') {
        ++pos;
    }
    if (pos == portStart || pos - portStart > 5) return false;
    if (pos < url.size() && url[pos] != L'/' && url[pos] != L'?') return false;
    // Reject '@' anywhere in authority.
    if (url.find(L'@', prefix.size()) < pos) return false;
    outOrigin = url.substr(0, pos) + L"/";
    return true;
}

bool isAllowedPinnedUrl(const std::wstring& url) {
    std::wstring origin;
    if (!extractLoopbackOrigin(url, origin)) return false;
    return !g_pinnedOrigin.empty() && origin == g_pinnedOrigin;
}

bool isAbsoluteWinPath(const std::wstring& p) {
    if (p.size() >= 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) &&
        p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) {
        return true;
    }
    return p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\';
}

bool verifyDirWritable(const std::wstring& dir, DWORD& outWinErr) {
    outWinErr = ERROR_SUCCESS;
    int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (rc != ERROR_SUCCESS && rc != ERROR_ALREADY_EXISTS && rc != ERROR_FILE_EXISTS) {
        outWinErr = static_cast<DWORD>(rc);
        return false;
    }
    std::wstring probe = dir + L"\\.ts3sb_write_probe_" + std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        outWinErr = GetLastError();
        return false;
    }
    CloseHandle(h);
    return true;
}

bool resolveUserDataFolder(std::wstring& outDir, HRESULT& outHr) {
    outHr = S_OK;
    std::wstring candidate;
    if (!g_overrideUserDataDir.empty() && isAbsoluteWinPath(g_overrideUserDataDir)) {
        candidate = g_overrideUserDataDir;
    } else {
        std::wstring base = getLocalAppDataBase();
        if (!base.empty() && isAbsoluteWinPath(base)) {
            candidate = base + L"\\TS3StreamBridge\\WebView2";
        }
    }

    DWORD winErr = ERROR_SUCCESS;
    if (!candidate.empty() && verifyDirWritable(candidate, winErr)) {
        outDir = candidate;
        return true;
    }

    // Fallback to temp directory if primary LocalAppData folder is not writable.
    wchar_t tmpBuf[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmpBuf);
    if (n > 0 && n < MAX_PATH) {
        std::wstring tmpDir(tmpBuf, n);
        while (tmpDir.size() > 3 && (tmpDir.back() == L'\\' || tmpDir.back() == L'/')) {
            tmpDir.pop_back();
        }
        tmpDir += L"\\TS3StreamBridge\\WebView2";
        DWORD tmpErr = ERROR_SUCCESS;
        if (verifyDirWritable(tmpDir, tmpErr)) {
            logLine(L"WARN primary UserDataFolder unwritable (" + candidate + L", winErr=" +
                    std::to_wstring(winErr) + L"); fell back to " + tmpDir);
            outDir = tmpDir;
            return true;
        }
        winErr = tmpErr;
    }

    outHr = HRESULT_FROM_WIN32(winErr != ERROR_SUCCESS ? winErr : ERROR_ACCESS_DENIED);
    return false;
}

void updateWebViewBounds() {
    if (!g_controller || !g_hwnd) return;
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    g_controller->put_Bounds(rc);
}

void setFullscreen(bool enable) {
    if (!g_hwnd || g_isFullscreen == enable) return;
    if (enable) {
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            return;
        }
        g_prevStyle = static_cast<DWORD>(GetWindowLongPtrW(g_hwnd, GWL_STYLE));
        GetWindowPlacement(g_hwnd, &g_prevPlacement);
        g_isFullscreen = true;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, g_prevStyle & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(g_hwnd, HWND_TOP,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        g_isFullscreen = false;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, g_prevStyle);
        SetWindowPlacement(g_hwnd, &g_prevPlacement);
        SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    updateWebViewBounds();
    if (g_webview) {
        g_webview->PostWebMessageAsJson(
            g_isFullscreen ? L"{\"type\":\"fullscreen_state\",\"fullscreen\":true}"
                           : L"{\"type\":\"fullscreen_state\",\"fullscreen\":false}"
        );
    }
}

void initWebView(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        reportFatalInitError(nullptr, L"ValidateHWND", E_HANDLE);
        return;
    }

    LPWSTR verStr = nullptr;
    HRESULT hrVer = GetAvailableCoreWebView2BrowserVersionString(nullptr, &verStr);
    if (SUCCEEDED(hrVer) && verStr) {
        g_runtimeVersion = verStr;
        CoTaskMemFree(verStr);
    }
    logLine(L"INFO GetAvailableCoreWebView2BrowserVersionString hr=" + formatHResult(hrVer) +
            L" version=" + (g_runtimeVersion.empty() ? L"(none)" : g_runtimeVersion) +
            L" targetSDK=" + std::wstring(CORE_WEBVIEW_TARGET_PRODUCT_VERSION));
    if (FAILED(hrVer)) {
        reportFatalInitError(hwnd, L"GetAvailableCoreWebView2BrowserVersionString", hrVer);
        return;
    }

    HRESULT hrUdf = S_OK;
    if (!resolveUserDataFolder(g_activeUserDataDir, hrUdf)) {
        reportFatalInitError(hwnd, L"ResolveUserDataFolder", hrUdf);
        return;
    }
    logLine(L"INFO UserDataFolder=" + g_activeUserDataDir);

    // Use the official CoreWebView2EnvironmentOptions implementation from WebView2EnvironmentOptions.h
    // so TargetCompatibleBrowserVersion defaults to CORE_WEBVIEW_TARGET_PRODUCT_VERSION (never empty L"").
    auto opts = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (!opts) {
        reportFatalInitError(hwnd, L"Make<CoreWebView2EnvironmentOptions>", E_OUTOFMEMORY);
        return;
    }
    HRESULT hrArgs = opts->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
    if (FAILED(hrArgs)) {
        logLine(L"WARN put_AdditionalBrowserArguments hr=" + formatHResult(hrArgs));
    }

    auto* envHandler = new EnvCompletedHandler([hwnd](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
        logLine(L"INFO EnvCompleted hr=" + formatHResult(hr));
        if (g_destroyed || !IsWindow(hwnd)) return S_OK;
        if (FAILED(hr) || !env) {
            reportFatalInitError(hwnd, L"CreateCoreWebView2EnvironmentCompleted", FAILED(hr) ? hr : E_FAIL);
            return hr;
        }

        if (g_env) { g_env->Release(); g_env = nullptr; }
        g_env = env;
        g_env->AddRef();

        auto* ctrlHandler = new ControllerCompletedHandler([hwnd](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
            logLine(L"INFO ControllerCompleted hr=" + formatHResult(hr2));
            if (g_destroyed || !IsWindow(hwnd)) {
                if (ctrl) ctrl->Close();
                return S_OK;
            }
            if (FAILED(hr2) || !ctrl) {
                reportFatalInitError(hwnd, L"CreateCoreWebView2ControllerCompleted", FAILED(hr2) ? hr2 : E_FAIL);
                return hr2;
            }
            g_controller = ctrl;
            g_controller->AddRef();
            HRESULT hrCore = g_controller->get_CoreWebView2(&g_webview);
            if (FAILED(hrCore) || !g_webview) {
                reportFatalInitError(hwnd, L"get_CoreWebView2", FAILED(hrCore) ? hrCore : E_FAIL);
                return hrCore;
            }

            // Dark background immediately to avoid white flash.
            ComPtr<ICoreWebView2Controller2> ctrl2;
            if (SUCCEEDED(g_controller->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
                COREWEBVIEW2_COLOR bg{255, 15, 18, 25};
                ctrl2->put_DefaultBackgroundColor(bg);
            }

            ComPtr<ICoreWebView2Settings> settings;
            if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                settings->put_AreDefaultContextMenusEnabled(TRUE);
                settings->put_AreDevToolsEnabled(TRUE);
                settings->put_IsStatusBarEnabled(FALSE);
                settings->put_IsZoomControlEnabled(FALSE);
            }

            EventRegistrationToken tok{};
            auto* fsHandler = new FullscreenChangedHandler([](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                BOOL fs = FALSE;
                if (SUCCEEDED(sender->get_ContainsFullScreenElement(&fs))) {
                    setFullscreen(fs != FALSE);
                }
                return S_OK;
            });
            g_webview->add_ContainsFullScreenElementChanged(fsHandler, &tok);
            fsHandler->Release();

            auto* msgHandler = new WebMessageHandler([hwnd](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR json = nullptr;
                if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json) {
                    std::wstring msg(json);
                    CoTaskMemFree(json);
                    if (msg.find(L"toggle_fullscreen") != std::wstring::npos) {
                        setFullscreen(!g_isFullscreen);
                    } else if (msg.find(L"exit_fullscreen") != std::wstring::npos) {
                        setFullscreen(false);
                    } else if (msg.find(L"focus") != std::wstring::npos) {
                        ShowWindow(hwnd, SW_RESTORE);
                        SetForegroundWindow(hwnd);
                    }
                }
                return S_OK;
            });
            g_webview->add_WebMessageReceived(msgHandler, &tok);
            msgHandler->Release();

            auto* permHandler = new PermissionHandler([](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                    std::wstring u(uri);
                    CoTaskMemFree(uri);
                    if (isAllowedPinnedUrl(u)) {
                        args->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
                        return S_OK;
                    }
                }
                args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                return S_OK;
            });
            g_webview->add_PermissionRequested(permHandler, &tok);
            permHandler->Release();

            auto* titleHandler = new TitleChangedHandler([hwnd](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                LPWSTR title = nullptr;
                if (SUCCEEDED(sender->get_DocumentTitle(&title)) && title) {
                    if (wcslen(title) > 0) {
                        SetWindowTextW(hwnd, title);
                        logLine(L"INFO DocumentTitleChanged title=" + std::wstring(title));
                    }
                    CoTaskMemFree(title);
                }
                return S_OK;
            });
            g_webview->add_DocumentTitleChanged(titleHandler, &tok);
            titleHandler->Release();

            auto* navHandler = new NavigationCompletedHandler([](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                BOOL isSuccess = FALSE;
                COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                args->get_IsSuccess(&isSuccess);
                args->get_WebErrorStatus(&status);
                logLine(L"INFO NavigationCompleted success=" + std::wstring(isSuccess ? L"true" : L"false") +
                        L" status=" + std::to_wstring(static_cast<int>(status)));
                return S_OK;
            });
            g_webview->add_NavigationCompleted(navHandler, &tok);
            navHandler->Release();

            auto* procFailedHandler = new ProcessFailedHandler([](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
                args->get_ProcessFailedKind(&kind);
                logLine(L"ERROR ProcessFailed kind=" + std::to_wstring(static_cast<int>(kind)));
                return S_OK;
            });
            g_webview->add_ProcessFailed(procFailedHandler, &tok);
            procFailedHandler->Release();

            // Handle F11 / Esc fullscreen accelerators even when WebView2 child window holds focus.
            {
                EventRegistrationToken accTok{};
                auto* accHandler = new AcceleratorKeyHandler([](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                    COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN;
                    UINT vkey = 0;
                    if (SUCCEEDED(args->get_KeyEventKind(&kind)) &&
                        (kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) &&
                        SUCCEEDED(args->get_VirtualKey(&vkey))) {
                        if (vkey == VK_F11) {
                            setFullscreen(!g_isFullscreen);
                            args->put_Handled(TRUE);
                        } else if (vkey == VK_ESCAPE && g_isFullscreen) {
                            setFullscreen(false);
                            args->put_Handled(TRUE);
                        }
                    }
                    return S_OK;
                });
                g_controller->add_AcceleratorKeyPressed(accHandler, &accTok);
                accHandler->Release();
            }

            updateWebViewBounds();
            g_controller->put_IsVisible(TRUE);

            if (!g_initialUrl.empty()) {
                HRESULT hrNav = g_webview->Navigate(g_initialUrl.c_str());
                logLine(L"INFO Navigate sync=" + formatHResult(hrNav));
                if (FAILED(hrNav)) {
                    reportFatalInitError(hwnd, L"Navigate", hrNav);
                    return hrNav;
                }
            }
            return S_OK;
        });

        HRESULT hrCreate = env->CreateCoreWebView2Controller(hwnd, ctrlHandler);
        ctrlHandler->Release();
        logLine(L"INFO CreateCoreWebView2Controller sync=" + formatHResult(hrCreate));
        if (FAILED(hrCreate)) {
            reportFatalInitError(hwnd, L"CreateCoreWebView2Controller", hrCreate);
        }
        return hrCreate;
    });

    HRESULT hrEnv = CreateCoreWebView2EnvironmentWithOptions(nullptr, g_activeUserDataDir.c_str(), opts.Get(), envHandler);
    envHandler->Release();
    logLine(L"INFO CreateCoreWebView2EnvironmentWithOptions sync=" + formatHResult(hrEnv));
    if (FAILED(hrEnv)) {
        reportFatalInitError(hwnd, L"CreateCoreWebView2EnvironmentWithOptions", hrEnv);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            updateWebViewBounds();
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_F11) {
                setFullscreen(!g_isFullscreen);
                return 0;
            }
            if (wParam == VK_ESCAPE && g_isFullscreen) {
                setFullscreen(false);
                return 0;
            }
            break;
        case WM_COPYDATA: {
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lParam);
            if (cds && cds->dwData == kMsgNavigate && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
                std::wstring url(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!url.empty() && url.back() == L'\0') url.pop_back();
                // Security: accept only URLs matching our pinned loopback backend origin.
                // Return FALSE when origin differs (e.g. restarted backend on new port) so caller opens a fresh viewer.
                if (isAllowedPinnedUrl(url)) {
                    g_initialUrl = url;
                    if (g_webview) {
                        g_webview->Navigate(url.c_str());
                    }
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    return TRUE;
                }
                return FALSE;
            }
            break;
        }
        case WM_DESTROY:
            g_destroyed = true;
            if (g_webview) { g_webview->Release(); g_webview = nullptr; }
            if (g_controller) { g_controller->Close(); g_controller->Release(); g_controller = nullptr; }
            if (g_env) { g_env->Release(); g_env = nullptr; }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--no-dialog") {
                g_noDialog = true;
            } else if (arg == L"--hidden") {
                g_startHidden = true;
            } else if (arg == L"--isolated") {
                g_isolated = true;
            } else if (arg == L"--user-data-dir" && i + 1 < argc) {
                g_overrideUserDataDir = argv[++i];
            } else if (arg == L"--log-file" && i + 1 < argc) {
                g_logFilePath = argv[++i];
            } else {
                std::wstring origin;
                if (extractLoopbackOrigin(arg, origin)) {
                    g_initialUrl = arg;
                    g_pinnedOrigin = origin;
                }
            }
        }
        LocalFree(argv);
    }

    initLogPath();
    logLine(L"INFO ts3streambridge-viewer starting origin=" + (g_pinnedOrigin.empty() ? L"(none)" : g_pinnedOrigin));

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logLine(L"INFO CoInitializeEx(STA) hr=" + formatHResult(hrCo));
    if (FAILED(hrCo)) {
        reportFatalInitError(nullptr, L"CoInitializeEx(COINIT_APARTMENTTHREADED)", hrCo);
        return 1;
    }

    if (g_initialUrl.empty()) {
        logLine(L"ERROR missing valid loopback URL argument");
        if (!g_noDialog) {
            MessageBoxW(nullptr, L"Usage: ts3streambridge-viewer.exe http://127.0.0.1:<port>/?token=...", L"TS3StreamBridge Viewer", MB_ICONINFORMATION);
        }
        CoUninitialize();
        return 1;
    }

    // If a viewer window for the SAME backend origin is already running, reuse and focus it via WM_COPYDATA.
    if (!g_isolated) {
        if (HWND existing = FindWindowW(kWindowClass, nullptr)) {
            COPYDATASTRUCT cds{};
            cds.dwData = kMsgNavigate;
            cds.cbData = static_cast<DWORD>((g_initialUrl.size() + 1) * sizeof(wchar_t));
            cds.lpData = const_cast<wchar_t*>(g_initialUrl.c_str());
            if (SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds)) == TRUE) {
                logLine(L"INFO reused existing viewer window via WM_COPYDATA");
                CoUninitialize();
                return 0;
            }
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(15, 18, 25));
    wc.lpszClassName = kWindowClass;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        HRESULT hrCls = HRESULT_FROM_WIN32(GetLastError());
        reportFatalInitError(nullptr, L"RegisterClassExW", hrCls);
        CoUninitialize();
        return 1;
    }

    g_hwnd = CreateWindowExW(
        0,
        kWindowClass,
        L"TS3StreamBridge",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 760,
        nullptr, nullptr, hInst, nullptr
    );

    if (!g_hwnd) {
        HRESULT hrWnd = HRESULT_FROM_WIN32(GetLastError());
        reportFatalInitError(nullptr, L"CreateWindowExW", hrWnd);
        CoUninitialize();
        return 1;
    }

    // Enable Windows 11 dark titlebar.
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));

    if (g_startHidden) {
        ShowWindow(g_hwnd, SW_HIDE);
    } else {
        ShowWindow(g_hwnd, nCmdShow);
        UpdateWindow(g_hwnd);
    }

    initWebView(g_hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    logLine(L"INFO ts3streambridge-viewer exiting code=" + std::to_wstring(static_cast<int>(msg.wParam)));
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
