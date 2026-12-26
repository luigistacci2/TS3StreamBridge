#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace ts3sbcap {

enum class AudioMode {
    None = 0,
    System = 1,
    App = 2,
};

// Captures system audio loopback or Windows 11 per-application process loopback (by PID),
// resampled to 48 kHz stereo PCM16 via WASAPI AUTOCONVERTPCM and encoded to 20ms Opus packets.
class AudioCapture {
public:
    using OpusCallback = std::function<void(const uint8_t* data, uint32_t len, uint64_t timestampUs)>;

    AudioCapture();
    ~AudioCapture();

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    bool start(AudioMode mode, DWORD targetPid, int bitrateBps, OpusCallback onOpus, std::string& errOut);
    void stop();

private:
    void captureLoop(AudioMode mode, DWORD targetPid, int bitrateBps);

    OpusCallback onOpus_;
    std::atomic<bool> running_{false};
    HANDLE stopEvent_ = nullptr;
    std::thread thread_;
};

} // namespace ts3sbcap
