#pragma once

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "pipe_server.h"

namespace ts3sb {

inline std::string normalizePath(std::string p) {
    for (char& c : p) {
        if (c == '/') c = '\\';
    }
    while (p.size() > 3 && p.back() == '\\') {
        p.pop_back();
    }
    if (p.size() == 2 && p[0] == '\\' && p[1] == '\\') {
        return p;
    }
    if (p.size() > 1 && p.back() == '\\' && !(p.size() == 3 && p[1] == ':')) {
        p.pop_back();
    }
    return p;
}

inline bool isAbsolutePath(const std::string& raw) {
    if (raw.size() >= 3 && std::isalpha(static_cast<unsigned char>(raw[0])) && raw[1] == ':' &&
        (raw[2] == '\\' || raw[2] == '/')) {
        return true;
    }
    if (raw.size() >= 2 && (raw[0] == '\\' || raw[0] == '/') && (raw[1] == '\\' || raw[1] == '/')) {
        return true;
    }
    return false;
}

inline std::string parentDirOf(const std::string& raw) {
    std::string p = normalizePath(raw);
    if (p.empty()) return {};
    size_t pos = p.find_last_of("\\/");
    if (pos == std::string::npos) return {};
    if (pos == 2 && p[1] == ':') {
        return p.substr(0, 3); // Keep drive root "C:\"
    }
    return p.substr(0, pos);
}

inline std::string fileStemOf(const std::string& raw) {
    std::string p = normalizePath(raw);
    size_t slash = p.find_last_of("\\/");
    std::string name = (slash == std::string::npos) ? p : p.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        return name.substr(0, dot);
    }
    return name;
}

inline std::string joinPath(const std::string& base, const std::string& rel) {
    if (base.empty()) return normalizePath(rel);
    if (rel.empty()) return normalizePath(base);
    std::string b = normalizePath(base);
    std::string r = normalizePath(rel);
    while (!r.empty() && r.front() == '\\') {
        r.erase(r.begin());
    }
    if (!b.empty() && b.back() == '\\') {
        return b + r;
    }
    return b + "\\" + r;
}

inline bool isRegularFile(const std::string& path) {
    if (path.empty()) return false;
    std::wstring w = utf8ToWide(path);
    DWORD attrs = GetFileAttributesW(w.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// Returns the absolute UTF-8 file path of the module (DLL or EXE) containing addressInModule,
// using GetModuleHandleExW + GetModuleFileNameW with dynamic buffer growth (independent of CWD).
inline std::string getModuleFilePath(const void* addressInModule) {
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(addressInModule),
            &hMod) || !hMod) {
        return {};
    }

    std::wstring buf(512, L'\0');
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        DWORD len = GetModuleFileNameW(hMod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1 && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            buf.resize(len);
            break;
        }
        if (buf.size() >= 32768) {
            buf.resize(len);
            break;
        }
        buf.resize(buf.size() * 2, L'\0');
    }

    // Strip Win32 extended-length prefix if present so downstream tools see standard paths.
    if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        buf = L"\\\\" + buf.substr(8);
    } else if (buf.rfind(L"\\\\?\\", 0) == 0) {
        buf = buf.substr(4);
    }

    return normalizePath(wideToUtf8(buf));
}

inline std::string getModuleDir(const void* addressInModule) {
    return parentDirOf(getModuleFilePath(addressInModule));
}

inline bool endsWithCaseInsensitive(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    size_t offset = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

inline bool equalsPathCaseInsensitive(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// Resolves the absolute path to ts3streambridge-backend.exe anchored to the loaded plugin DLL path
// (derived via GetModuleFileNameW). Never falls back to CWD or relative "\ts3streambridge_win64\...".
inline std::string resolveBackendExePath(const std::string& dllPathOrDir,
                                         const std::string& ts3ReportedPluginDir = {}) {
    std::string primaryDir;
    std::string dllStem = "ts3streambridge_win64";

    std::string normPrimary = normalizePath(dllPathOrDir);
    if (!normPrimary.empty() && isAbsolutePath(normPrimary)) {
        if (endsWithCaseInsensitive(normPrimary, ".dll") || endsWithCaseInsensitive(normPrimary, ".exe")) {
            primaryDir = parentDirOf(normPrimary);
            std::string stem = fileStemOf(normPrimary);
            if (!stem.empty()) {
                dllStem = stem;
            }
        } else {
            primaryDir = normPrimary;
        }
    }

    std::vector<std::string> baseDirs;
    auto addBase = [&](const std::string& dir) {
        std::string n = normalizePath(dir);
        if (n.empty() || !isAbsolutePath(n)) return;
        for (const auto& existing : baseDirs) {
            if (equalsPathCaseInsensitive(existing, n)) return;
        }
        baseDirs.push_back(n);
    };

    addBase(primaryDir);
    addBase(ts3ReportedPluginDir);

    std::vector<std::string> candidates;
    auto addCand = [&](const std::string& c) {
        for (const auto& existing : candidates) {
            if (equalsPathCaseInsensitive(existing, c)) return;
        }
        candidates.push_back(c);
    };

    for (const auto& base : baseDirs) {
        addCand(joinPath(joinPath(base, dllStem), "ts3streambridge-backend.exe"));
        addCand(joinPath(joinPath(base, "ts3streambridge_win64"), "ts3streambridge-backend.exe"));
        addCand(joinPath(joinPath(base, "ts3streambridge"), "ts3streambridge-backend.exe"));
        addCand(joinPath(base, "ts3streambridge-backend.exe"));
    }

    for (const auto& cand : candidates) {
        if (isRegularFile(cand)) {
            return cand;
        }
    }

    if (!candidates.empty()) {
        return candidates.front();
    }
    return {};
}

inline std::string stripTs3PlatformSuffix(const std::string& stem) {
    std::string out = stem;
    if (out.size() > 3 &&
        std::tolower(static_cast<unsigned char>(out[0])) == 'l' &&
        std::tolower(static_cast<unsigned char>(out[1])) == 'i' &&
        std::tolower(static_cast<unsigned char>(out[2])) == 'b') {
        out.erase(0, 3);
    }
    static const char* const kSuffixes[] = {
        "_linux_amd64", "_linux_x86", "_win64", "_win32",
        "_amd64", "_x64", "_x86", "_mac", "_i386", "_ppc"
    };
    for (const char* suf : kSuffixes) {
        std::string s(suf);
        if (out.size() > s.size() && endsWithCaseInsensitive(out, s)) {
            out.erase(out.size() - s.size());
            break;
        }
    }
    return out;
}

// Resolves the exact menu icon path searched by TeamSpeak 3 Client 3.1-3.6:
// TS3 strips both the DLL extension and architecture suffix (e.g. "_win64") from
// ts3streambridge_win64.dll and loads icons from <pluginsDir>\ts3streambridge\<iconFile>.
inline std::string resolveMenuIconPath(const std::string& dllPathOrDir, const std::string& iconFile) {
    std::string norm = normalizePath(dllPathOrDir);
    if (norm.empty() || !isAbsolutePath(norm) || iconFile.empty()) return {};
    std::string baseDir = norm;
    std::string baseName = "ts3streambridge";
    if (endsWithCaseInsensitive(norm, ".dll") || endsWithCaseInsensitive(norm, ".exe")) {
        baseDir = parentDirOf(norm);
        std::string stripped = stripTs3PlatformSuffix(fileStemOf(norm));
        if (!stripped.empty()) baseName = stripped;
    }
    return joinPath(joinPath(baseDir, baseName), iconFile);
}

// Resolves an absolute config directory for TS3StreamBridge, falling back cleanly if TS3 getConfigPath is empty.
inline std::string resolveConfigDir(const std::string& ts3ReportedConfigDir,
                                    const std::string& moduleDir) {
    std::string normCfg = normalizePath(ts3ReportedConfigDir);
    if (!normCfg.empty() && isAbsolutePath(normCfg)) {
        return joinPath(normCfg, "ts3streambridge");
    }
    std::string normMod = normalizePath(moduleDir);
    if (!normMod.empty() && isAbsolutePath(normMod)) {
        std::string parent = parentDirOf(normMod);
        if (!parent.empty() && isAbsolutePath(parent)) {
            return joinPath(parent, "ts3streambridge");
        }
        return joinPath(normMod, "ts3streambridge");
    }
    return {};
}

} // namespace ts3sb
