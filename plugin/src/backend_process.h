#pragma once

#include <Windows.h>
#include <mutex>
#include <string>

namespace ts3sb {

// Launches and supervises ts3streambridge-backend.exe inside a Win32 Job Object
// (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) so the backend never orphans if TS3 exits or crashes.
class BackendProcess {
public:
    BackendProcess();
    ~BackendProcess();

    BackendProcess(const BackendProcess&) = delete;
    BackendProcess& operator=(const BackendProcess&) = delete;

    struct LaunchConfig {
        std::string exePath;
        std::string workingDir;
        std::string pipeName;
        std::string sessionToken;
        std::string pluginDir;
        std::string configDir;
    };

    bool start(const LaunchConfig& cfg, std::string& errOut);
    void stop(DWORD waitMs = 3000);
    bool isRunning() const;

private:
    mutable std::mutex mu_;
    HANDLE jobHandle_ = nullptr;
    HANDLE processHandle_ = nullptr;
    DWORD processId_ = 0;
};

} // namespace ts3sb
