#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>

namespace ts3sbcap {

// Captures any Windows monitor (HMONITOR) or individual window (HWND) directly onto a D3D11 GPU texture
// via Windows.Graphics.Capture (WGC).
class WgcCapture {
public:
    using FrameCallback = std::function<void(ID3D11Texture2D* bgraTex)>;

    WgcCapture();
    ~WgcCapture();

    WgcCapture(const WgcCapture&) = delete;
    WgcCapture& operator=(const WgcCapture&) = delete;

    bool startMonitor(ID3D11Device* device, HMONITOR hMon, bool borderless, FrameCallback onFrame, std::string& errOut);
    bool startWindow(ID3D11Device* device, HWND hwnd, bool borderless, FrameCallback onFrame, std::string& errOut);
    void stop();

    bool isClosed() const;
    bool isBorderlessActive() const;
    std::string borderlessStatus() const;

    // Queries official GraphicsCaptureAccess::RequestAccessAsync(Borderless) without starting capture.
    static std::string probeBorderlessAccess(bool& allowedOut);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ts3sbcap
