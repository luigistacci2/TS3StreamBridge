#include "wgc_capture.h"

#include <dxgi.h>
#include <inspectable.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <chrono>
#include <iostream>
#include <mutex>

namespace ts3sbcap {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace dx = winrt::Windows::Graphics::DirectX;
namespace d3d = winrt::Windows::Graphics::DirectX::Direct3D11;
namespace meta = winrt::Windows::Foundation::Metadata;
namespace aca = winrt::Windows::Security::Authorization::AppCapabilityAccess;

namespace {

std::string accessStatusToString(aca::AppCapabilityAccessStatus st) {
    switch (st) {
        case aca::AppCapabilityAccessStatus::Allowed:
            return "allowed";
        case aca::AppCapabilityAccessStatus::DeniedByUser:
            return "denied_by_user";
        case aca::AppCapabilityAccessStatus::DeniedBySystem:
            return "denied_by_system";
        case aca::AppCapabilityAccessStatus::NotDeclaredByApp:
            return "not_declared_by_app";
        case aca::AppCapabilityAccessStatus::UserPromptRequired:
            return "user_prompt_required";
        default:
            return "unknown";
    }
}

} // namespace

struct WgcCapture::Impl {
    std::mutex cbMu;
    d3d::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool framePool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameArrivedToken{};
    winrt::event_token closedToken{};
    winrt::Windows::Graphics::SizeInt32 lastSize{0, 0};
    FrameCallback onFrame;
    std::atomic<bool> closed{false};
    std::atomic<bool> active{false};
    std::atomic<bool> borderlessActive{false};
    std::string borderlessStatusStr = "border_enabled";

    bool startWithItem(ID3D11Device* device, wgc::GraphicsCaptureItem captureItem, bool borderless, FrameCallback cb, std::string& errOut) {
        if (!captureItem) {
            errOut = "Failed to create GraphicsCaptureItem";
            return false;
        }
        onFrame = std::move(cb);
        item = std::move(captureItem);
        borderlessActive.store(false);
        borderlessStatusStr = borderless ? "pending" : "disabled_by_user";

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
            errOut = "Failed to query IDXGIDevice";
            return false;
        }

        winrt::com_ptr<IInspectable> inspectable;
        if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.put()))) {
            errOut = "CreateDirect3D11DeviceFromDXGIDevice failed";
            return false;
        }
        winrtDevice = inspectable.as<d3d::IDirect3DDevice>();
        lastSize = item.Size();
        if (lastSize.Width <= 0 || lastSize.Height <= 0) {
            errOut = "Capture source has empty dimensions";
            return false;
        }

        framePool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            winrtDevice,
            dx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            2,
            lastSize
        );
        session = framePool.CreateCaptureSession(item);
        try {
            session.IsCursorCaptureEnabled(true);
        } catch (...) {
        }

        if (borderless) {
            try {
                bool hasProp = meta::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession",
                    L"IsBorderRequired"
                );
                if (!hasProp) {
                    borderlessStatusStr = "unsupported_os";
                } else {
                    bool accessGranted = false;
                    borderlessStatusStr = WgcCapture::probeBorderlessAccess(accessGranted);
                    if (accessGranted) {
                        session.IsBorderRequired(false);
                        if (!session.IsBorderRequired()) {
                            borderlessActive.store(true);
                            borderlessStatusStr = "active";
                        } else {
                            borderlessStatusStr = "kept_by_os";
                        }
                    }
                }
            } catch (const winrt::hresult_error& e) {
                borderlessActive.store(false);
                borderlessStatusStr = "error_hr_" + std::to_string(static_cast<uint32_t>(e.code().value));
            } catch (...) {
                borderlessActive.store(false);
                borderlessStatusStr = "error";
            }
        }
        std::cerr << "WGC_BORDERLESS requested=" << (borderless ? 1 : 0)
                  << " active=" << (borderlessActive.load() ? 1 : 0)
                  << " status=" << borderlessStatusStr << "\n";

        closedToken = item.Closed([this](auto&&, auto&&) {
            closed.store(true);
        });

        frameArrivedToken = framePool.FrameArrived([this](wgc::Direct3D11CaptureFramePool const& sender, auto&&) {
            std::lock_guard<std::mutex> lk(cbMu);
            if (!active.load()) return;
            try {
                auto frame = sender.TryGetNextFrame();
                if (!frame) return;

                auto contentSize = frame.ContentSize();
                if (contentSize.Width > 0 && contentSize.Height > 0 &&
                    (contentSize.Width != lastSize.Width || contentSize.Height != lastSize.Height)) {
                    lastSize = contentSize;
                    framePool.Recreate(
                        winrtDevice,
                        dx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                        2,
                        lastSize
                    );
                }

                auto surface = frame.Surface();
                if (!surface) return;

                auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
                if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex && onFrame) {
                    onFrame(tex.Get());
                }
            } catch (...) {
                // Ignore transient WinRT capture/resize/device-lost exceptions.
            }
        });

        active.store(true);
        session.StartCapture();
        return true;
    }

    void stop() {
        // Move WinRT handles out under cbMu so we never hold cbMu across FramePool::Close()
        // (avoids deadlock if a free-threaded FrameArrived callback is waiting on cbMu).
        wgc::Direct3D11CaptureFramePool localPool{nullptr};
        wgc::GraphicsCaptureSession localSession{nullptr};
        wgc::GraphicsCaptureItem localItem{nullptr};
        d3d::IDirect3DDevice localDevice{nullptr};
        winrt::event_token localFrameToken{};
        winrt::event_token localClosedToken{};
        {
            std::lock_guard<std::mutex> lk(cbMu);
            active.store(false);
            onFrame = nullptr;
            localFrameToken = frameArrivedToken;
            frameArrivedToken = {};
            localClosedToken = closedToken;
            closedToken = {};
            localSession = std::move(session);
            localPool = std::move(framePool);
            localItem = std::move(item);
            localDevice = std::move(winrtDevice);
        }
        if (localPool && localFrameToken.value != 0) {
            try { localPool.FrameArrived(localFrameToken); } catch (...) {}
        }
        if (localItem && localClosedToken.value != 0) {
            try { localItem.Closed(localClosedToken); } catch (...) {}
        }
        if (localSession) {
            try { localSession.Close(); } catch (...) {}
        }
        if (localPool) {
            try { localPool.Close(); } catch (...) {}
        }
    }
};

WgcCapture::WgcCapture() : impl_(std::make_unique<Impl>()) {}

WgcCapture::~WgcCapture() {
    stop();
}

bool WgcCapture::startMonitor(ID3D11Device* device, HMONITOR hMon, bool borderless, FrameCallback onFrame, std::string& errOut) {
    if (!hMon) {
        errOut = "Invalid HMONITOR";
        return false;
    }
    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        HRESULT hr = interop->CreateForMonitor(
            hMon,
            winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
            winrt::put_abi(item)
        );
        if (FAILED(hr)) {
            errOut = "CreateForMonitor failed (hr=" + std::to_string(static_cast<uint32_t>(hr)) + ")";
            return false;
        }
        return impl_->startWithItem(device, std::move(item), borderless, std::move(onFrame), errOut);
    } catch (const winrt::hresult_error& e) {
        errOut = "WGC monitor capture error: " + winrt::to_string(e.message());
        return false;
    }
}

bool WgcCapture::startWindow(ID3D11Device* device, HWND hwnd, bool borderless, FrameCallback onFrame, std::string& errOut) {
    if (!hwnd || !IsWindow(hwnd)) {
        errOut = "Invalid HWND";
        return false;
    }
    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        HRESULT hr = interop->CreateForWindow(
            hwnd,
            winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
            winrt::put_abi(item)
        );
        if (FAILED(hr)) {
            errOut = "CreateForWindow failed (hr=" + std::to_string(static_cast<uint32_t>(hr)) + ")";
            return false;
        }
        return impl_->startWithItem(device, std::move(item), borderless, std::move(onFrame), errOut);
    } catch (const winrt::hresult_error& e) {
        errOut = "WGC window capture error: " + winrt::to_string(e.message());
        return false;
    }
}

void WgcCapture::stop() {
    if (impl_) {
        impl_->stop();
    }
}

bool WgcCapture::isClosed() const {
    return impl_ && impl_->closed.load();
}

bool WgcCapture::isBorderlessActive() const {
    return impl_ && impl_->borderlessActive.load();
}

std::string WgcCapture::borderlessStatus() const {
    return impl_ ? impl_->borderlessStatusStr : "unknown";
}

std::string WgcCapture::probeBorderlessAccess(bool& allowedOut) {
    allowedOut = false;
    try {
        if (!meta::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession",
                L"IsBorderRequired")) {
            return "unsupported_os";
        }
        if (!meta::ApiInformation::IsTypePresent(L"Windows.Graphics.Capture.GraphicsCaptureAccess")) {
            return "unsupported_access_api";
        }
        auto op = wgc::GraphicsCaptureAccess::RequestAccessAsync(
            wgc::GraphicsCaptureAccessKind::Borderless
        );
        if (op.wait_for(std::chrono::seconds(2)) != winrt::Windows::Foundation::AsyncStatus::Completed) {
            try { op.Cancel(); } catch (...) {}
            return "timeout";
        }
        auto status = op.GetResults();
        allowedOut = (status == aca::AppCapabilityAccessStatus::Allowed);
        return accessStatusToString(status);
    } catch (const winrt::hresult_error& e) {
        return "error_hr_" + std::to_string(static_cast<uint32_t>(e.code().value));
    } catch (...) {
        return "error";
    }
}

} // namespace ts3sbcap
