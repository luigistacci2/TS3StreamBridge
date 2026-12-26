#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ts3sbcap {

struct MonitorInfo {
    std::string id;
    HMONITOR hMonitor = nullptr;
    std::string name;
    int width = 0;
    int height = 0;
    bool primary = false;
};

struct WindowInfo {
    std::string id;
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::string title;
    std::string processName;
    int width = 0;
    int height = 0;
};

struct EncoderProbe {
    bool hardwareAvailable = false;
    std::string hardwareName;
};

std::vector<MonitorInfo> enumerateMonitors();
std::vector<WindowInfo> enumerateWindows();
EncoderProbe probeHardwareH264Encoder();
std::string buildSourcesJson();

HMONITOR findMonitorById(const std::string& id);
HWND findWindowById(const std::string& id);

} // namespace ts3sbcap
