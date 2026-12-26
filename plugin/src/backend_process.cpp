#include "backend_process.h"
#include "pipe_server.h"

#include <algorithm>
#include <map>
#include <vector>

namespace ts3sb {

BackendProcess::BackendProcess() = default;

BackendProcess::~BackendProcess() {
    stop();
}

static std::vector<wchar_t> buildEnvironmentBlock(const std::map<std::wstring, std::wstring>& overrides) {
    // Case-insensitive merge with current process environment so PATH, APPDATA, SystemRoot, etc. survive.
    struct CiLess {
        bool operator()(const std::wstring& a, const std::wstring& b) const {
            return _wcsicmp(a.c_str(), b.c_str()) < 0;
        }
    };
    std::map<std::wstring, std::wstring, CiLess> envMap;

    LPWCH rawEnv = GetEnvironmentStringsW();
    if (rawEnv) {
        const wchar_t* cur = rawEnv;
        while (*cur != L'\0') {
            std::wstring entry(cur);
            cur += entry.size() + 1;
            size_t eq = entry.find(L'=');
            if (eq != std::wstring::npos && eq > 0) {
                envMap[entry.substr(0, eq)] = entry.substr(eq + 1);
            }
        }
        FreeEnvironmentStringsW(rawEnv);
    }

    for (const auto& kv : overrides) {
        envMap[kv.first] = kv.second;
    }

    std::vector<wchar_t> block;
    for (const auto& kv : envMap) {
        std::wstring line = kv.first + L"=" + kv.second;
        block.insert(block.end(), line.begin(), line.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

bool BackendProcess::start(const LaunchConfig& cfg, std::string& errOut) {
    std::lock_guard<std::mutex> lk(mu_);
    if (processHandle_) {
        DWORD exitCode = 0;
        if (GetExitCodeProcess(processHandle_, &exitCode) && exitCode == STILL_ACTIVE) {
            return true;
        }
        CloseHandle(processHandle_);
        processHandle_ = nullptr;
        processId_ = 0;
    }

    std::wstring wExe = utf8ToWide(cfg.exePath);
    if (GetFileAttributesW(wExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        errOut = "Backend executable not found: " + cfg.exePath;
        return false;
    }

    if (!jobHandle_) {
        jobHandle_ = CreateJobObjectW(nullptr, nullptr);
        if (jobHandle_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(jobHandle_, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
    }

    std::map<std::wstring, std::wstring> envOverrides;
    envOverrides[L"TS3SB_PIPE"] = utf8ToWide(cfg.pipeName);
    envOverrides[L"TS3SB_TOKEN"] = utf8ToWide(cfg.sessionToken);
    envOverrides[L"TS3SB_PLUGIN_DIR"] = utf8ToWide(cfg.pluginDir);
    envOverrides[L"TS3SB_CONFIG_DIR"] = utf8ToWide(cfg.configDir);
    envOverrides[L"TS3SB_PARENT_PID"] = std::to_wstring(GetCurrentProcessId());

    std::vector<wchar_t> envBlock = buildEnvironmentBlock(envOverrides);

    std::wstring cmdLine = L"\"" + wExe + L"\"";
    std::wstring wWorkDir = utf8ToWide(cfg.workingDir);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;
    BOOL ok = CreateProcessW(
        wExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        FALSE,
        flags,
        envBlock.data(),
        wWorkDir.empty() ? nullptr : wWorkDir.c_str(),
        &si,
        &pi
    );

    if (!ok) {
        errOut = "CreateProcessW failed with Win32 error " + std::to_string(GetLastError());
        return false;
    }

    if (jobHandle_) {
        AssignProcessToJobObject(jobHandle_, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    processHandle_ = pi.hProcess;
    processId_ = pi.dwProcessId;
    return true;
}

void BackendProcess::stop(DWORD waitMs) {
    HANDLE proc = nullptr;
    HANDLE job = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        proc = processHandle_;
        job = jobHandle_;
        processHandle_ = nullptr;
        jobHandle_ = nullptr;
        processId_ = 0;
    }

    if (proc) {
        if (WaitForSingleObject(proc, waitMs) == WAIT_TIMEOUT) {
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 1000);
        }
        CloseHandle(proc);
    }
    if (job) {
        CloseHandle(job);
    }
}

bool BackendProcess::isRunning() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (!processHandle_) return false;
    DWORD exitCode = 0;
    return GetExitCodeProcess(processHandle_, &exitCode) && exitCode == STILL_ACTIVE;
}

} // namespace ts3sb
