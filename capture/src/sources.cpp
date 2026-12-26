#include "sources.h"
#include "framing.h"

#include <dwmapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>

#include <sstream>

namespace ts3sbcap {

static BOOL CALLBACK enumMonitorProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* list = reinterpret_cast<std::vector<MonitorInfo>*>(lParam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

    MonitorInfo info{};
    size_t idx = list->size();
    info.id = "monitor:" + std::to_string(idx);
    info.hMonitor = hMon;
    info.width = mi.rcMonitor.right - mi.rcMonitor.left;
    info.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;

    std::ostringstream name;
    name << "Display " << (idx + 1) << " (" << info.width << "x" << info.height << ")";
    if (info.primary) name << " [Primary]";
    info.name = name.str();

    list->push_back(std::move(info));
    return TRUE;
}

std::vector<MonitorInfo> enumerateMonitors() {
    std::vector<MonitorInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, enumMonitorProc, reinterpret_cast<LPARAM>(&out));
    return out;
}

static std::string getProcessBasename(DWORD pid) {
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t buf[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::string name;
    if (QueryFullProcessImageNameW(proc, 0, buf, &len) && len > 0) {
        std::wstring full(buf, len);
        size_t pos = full.find_last_of(L"\\/");
        name = wideToUtf8(pos == std::wstring::npos ? full : full.substr(pos + 1));
    }
    CloseHandle(proc);
    return name;
}

static BOOL CALLBACK enumWindowProc(HWND hwnd, LPARAM lParam) {
    auto* list = reinterpret_cast<std::vector<WindowInfo>*>(lParam);
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_TOOLWINDOW) return TRUE;

    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }

    int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen <= 0) return TRUE;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return TRUE;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 64 || h < 64) return TRUE;

    std::wstring wTitle(static_cast<size_t>(titleLen) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, wTitle.data(), titleLen + 1);
    if (copied <= 0) return TRUE;
    wTitle.resize(static_cast<size_t>(copied));

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;

    WindowInfo info{};
    info.hwnd = hwnd;
    info.pid = pid;
    info.id = "window:" + std::to_string(reinterpret_cast<uintptr_t>(hwnd));
    info.title = wideToUtf8(wTitle);
    info.processName = getProcessBasename(pid);
    info.width = w;
    info.height = h;
    list->push_back(std::move(info));
    return TRUE;
}

std::vector<WindowInfo> enumerateWindows() {
    std::vector<WindowInfo> out;
    EnumWindows(enumWindowProc, reinterpret_cast<LPARAM>(&out));
    return out;
}

EncoderProbe probeHardwareH264Encoder() {
    EncoderProbe probe{};
    MFT_REGISTER_TYPE_INFO inType{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, MFVideoFormat_H264};

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &inType,
        &outType,
        &activates,
        &count
    );
    if (SUCCEEDED(hr) && count > 0 && activates) {
        probe.hardwareAvailable = true;
        wchar_t* name = nullptr;
        UINT32 nameLen = 0;
        if (SUCCEEDED(activates[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nameLen)) && name) {
            probe.hardwareName = wideToUtf8(std::wstring(name, nameLen));
            CoTaskMemFree(name);
        }
        for (UINT32 i = 0; i < count; ++i) {
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
    }
    return probe;
}

std::string buildSourcesJson() {
    auto monitors = enumerateMonitors();
    auto windows = enumerateWindows();
    auto enc = probeHardwareH264Encoder();

    std::ostringstream oss;
    oss << "{\"hw_encoder_available\":" << (enc.hardwareAvailable ? "true" : "false")
        << ",\"hw_encoder_name\":\"" << jsonEscape(enc.hardwareName) << "\""
        << ",\"monitors\":[";
    for (size_t i = 0; i < monitors.size(); ++i) {
        if (i) oss << ",";
        oss << "{\"id\":\"" << jsonEscape(monitors[i].id) << "\""
            << ",\"name\":\"" << jsonEscape(monitors[i].name) << "\""
            << ",\"width\":" << monitors[i].width
            << ",\"height\":" << monitors[i].height
            << ",\"primary\":" << (monitors[i].primary ? "true" : "false") << "}";
    }
    oss << "],\"windows\":[";
    for (size_t i = 0; i < windows.size(); ++i) {
        if (i) oss << ",";
        oss << "{\"id\":\"" << jsonEscape(windows[i].id) << "\""
            << ",\"hwnd\":" << reinterpret_cast<uintptr_t>(windows[i].hwnd)
            << ",\"pid\":" << windows[i].pid
            << ",\"title\":\"" << jsonEscape(windows[i].title) << "\""
            << ",\"process\":\"" << jsonEscape(windows[i].processName) << "\""
            << ",\"width\":" << windows[i].width
            << ",\"height\":" << windows[i].height << "}";
    }
    oss << "]}";
    return oss.str();
}

HMONITOR findMonitorById(const std::string& id) {
    auto monitors = enumerateMonitors();
    for (const auto& m : monitors) {
        if (m.id == id) return m.hMonitor;
    }
    if (!monitors.empty()) {
        for (const auto& m : monitors) {
            if (m.primary) return m.hMonitor;
        }
        return monitors.front().hMonitor;
    }
    return nullptr;
}

HWND findWindowById(const std::string& id) {
    const std::string prefix = "window:";
    std::string numStr = id;
    if (id.rfind(prefix, 0) == 0) {
        numStr = id.substr(prefix.size());
    }
    try {
        uintptr_t v = static_cast<uintptr_t>(std::stoull(numStr));
        HWND hwnd = reinterpret_cast<HWND>(v);
        if (IsWindow(hwnd)) return hwnd;
    } catch (...) {
    }
    return nullptr;
}

} // namespace ts3sbcap
