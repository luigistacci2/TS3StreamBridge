#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace ts3sb {

enum class PeerCmdKind {
    Unknown = 0,
    Live,
    Stop,
    Sync,
};

struct PeerCmd {
    PeerCmdKind kind = PeerCmdKind::Unknown;
    std::string streamId;
    uint64_t companionClid = 0;
    uint64_t channelId = 0;
    bool audio = false;
    std::string source;
    std::string name;
};

inline bool isValidStreamId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (unsigned char c : id) {
        if (!std::isalnum(c) && c != '-' && c != '_') {
            return false;
        }
    }
    return true;
}

inline std::string sanitizePeerField(const std::string& raw, size_t maxLen = 80) {
    std::string out;
    out.reserve(raw.size() < maxLen ? raw.size() : maxLen);
    for (unsigned char c : raw) {
        if (c < 0x20 || c == 0x7F || c == '|') {
            continue;
        }
        if (out.size() >= maxLen) break;
        out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline std::string normalizePeerSource(const std::string& raw) {
    if (raw == "window" || raw == "camera" || raw == "session" || raw == "screen") {
        return raw;
    }
    return "screen";
}

inline std::string formatPeerLiveCmd(
    const std::string& streamId,
    uint64_t companionClid,
    uint64_t channelId,
    bool audio,
    const std::string& source,
    const std::string& name
) {
    if (!isValidStreamId(streamId)) return "";
    std::ostringstream oss;
    oss << "TS3SB1|LIVE|" << streamId
        << "|" << companionClid
        << "|" << channelId
        << "|" << (audio ? "1" : "0")
        << "|" << normalizePeerSource(source)
        << "|" << sanitizePeerField(name, 80);
    return oss.str();
}

inline std::string formatPeerStopCmd(const std::string& streamId) {
    if (!isValidStreamId(streamId)) return "";
    return "TS3SB1|STOP|" + streamId;
}

inline std::string formatPeerSyncCmd() {
    return "TS3SB1|SYNC";
}

inline bool parseUInt64Strict(const std::string& s, uint64_t& out) {
    if (s.empty() || s.size() > 20) return false;
    uint64_t val = 0;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
        uint64_t digit = static_cast<uint64_t>(c - '0');
        if (val > (UINT64_MAX - digit) / 10) return false;
        val = val * 10 + digit;
    }
    out = val;
    return true;
}

inline bool parsePeerCmd(const std::string& raw, PeerCmd& out) {
    out = PeerCmd{};
    if (raw.rfind("TS3SB1|", 0) != 0 || raw.size() > 512) {
        return false;
    }

    std::vector<std::string> parts;
    size_t start = 0;
    while (parts.size() < 7) {
        size_t sep = raw.find('|', start);
        if (sep == std::string::npos) {
            parts.push_back(raw.substr(start));
            start = std::string::npos;
            break;
        }
        parts.push_back(raw.substr(start, sep - start));
        start = sep + 1;
    }
    if (start != std::string::npos) {
        parts.push_back(raw.substr(start));
    }

    if (parts.size() < 2 || parts[0] != "TS3SB1") {
        return false;
    }

    if (parts[1] == "SYNC") {
        out.kind = PeerCmdKind::Sync;
        return true;
    }

    if (parts[1] == "STOP") {
        if (parts.size() < 3 || !isValidStreamId(parts[2])) return false;
        out.kind = PeerCmdKind::Stop;
        out.streamId = parts[2];
        return true;
    }

    if (parts[1] == "LIVE") {
        if (parts.size() < 7 || !isValidStreamId(parts[2])) return false;
        uint64_t compClid = 0;
        uint64_t chId = 0;
        if (!parseUInt64Strict(parts[3], compClid)) return false;
        if (!parseUInt64Strict(parts[4], chId)) return false;
        out.kind = PeerCmdKind::Live;
        out.streamId = parts[2];
        out.companionClid = compClid;
        out.channelId = chId;
        out.audio = (parts[5] == "1");
        out.source = normalizePeerSource(parts[6]);
        if (parts.size() >= 8) {
            out.name = sanitizePeerField(parts[7], 80);
        }
        if (out.name.empty()) {
            out.name = "Stream";
        }
        return true;
    }

    return false;
}

} // namespace ts3sb
