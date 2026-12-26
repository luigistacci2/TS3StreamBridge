#pragma once

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace ts3sbcap {

// Binary frame header written to stdout (little-endian, 20 bytes):
// [0..3]  Magic: 'T','3','S','B'
// [4]     Kind: 1=H264 Annex-B video, 2=Opus 48kHz stereo audio (20ms), 3=Telemetry JSON, 4=VP9, 5=VP8
// [5]     Flags: bit0=keyframe(IDR), bit1=hw_encoded
// [6..7]  Reserved (0)
// [8..15] TimestampUs (uint64 monotonic microseconds)
// [16..19] PayloadLen (uint32)
#pragma pack(push, 1)
struct FrameHeader {
    char magic[4];
    uint8_t kind;
    uint8_t flags;
    uint16_t reserved;
    uint64_t timestampUs;
    uint32_t payloadLen;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 20, "FrameHeader must be 20 bytes");

constexpr uint8_t kKindVideoH264 = 1;
constexpr uint8_t kKindAudioOpus = 2;
constexpr uint8_t kKindTelemetry = 3;
constexpr uint8_t kKindVideoVP9  = 4;
constexpr uint8_t kKindVideoVP8  = 5;

constexpr uint8_t kFlagKeyframe  = 0x01;
constexpr uint8_t kFlagHwEncoded = 0x02;

class FrameWriter {
public:
    explicit FrameWriter(HANDLE outHandle) : handle_(outHandle) {}

    bool writeFrame(uint8_t kind, uint8_t flags, uint64_t timestampUs, const void* data, uint32_t len) {
        std::lock_guard<std::mutex> lk(mu_);
        FrameHeader hdr{};
        hdr.magic[0] = 'T';
        hdr.magic[1] = '3';
        hdr.magic[2] = 'S';
        hdr.magic[3] = 'B';
        hdr.kind = kind;
        hdr.flags = flags;
        hdr.reserved = 0;
        hdr.timestampUs = timestampUs;
        hdr.payloadLen = len;

        if (!writeAll(&hdr, sizeof(hdr))) return false;
        if (len > 0 && data) {
            if (!writeAll(data, len)) return false;
        }
        return true;
    }

private:
    bool writeAll(const void* ptr, size_t len) {
        const auto* p = static_cast<const uint8_t*>(ptr);
        while (len > 0) {
            DWORD written = 0;
            if (!WriteFile(handle_, p, static_cast<DWORD>(len), &written, nullptr) || written == 0) {
                return false;
            }
            p += written;
            len -= written;
        }
        return true;
    }

    HANDLE handle_;
    std::mutex mu_;
};

inline uint64_t nowMonotonicUs() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER cur{};
    QueryPerformanceCounter(&cur);
    return static_cast<uint64_t>((cur.QuadPart * 1000000ULL) / static_cast<uint64_t>(freq.QuadPart));
}

inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

} // namespace ts3sbcap
