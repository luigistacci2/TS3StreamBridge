/*
 * TS3StreamBridge Capture Worker — Native Windows x64 Screen/Window/App Capture + VP9/VP8/NVENC H.264 + WASAPI Opus
 */

#include <Windows.h>
#include <d3d11_4.h>
#include <io.h>
#include <fcntl.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <winrt/base.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#include "audio_capture.h"
#include "framing.h"
#include "h264_encoder.h"
#include "sources.h"
#include "vpx_encoder.h"
#include "wgc_capture.h"

using Microsoft::WRL::ComPtr;

namespace {

bool createD3D11Device(ComPtr<ID3D11Device>& outDev, ComPtr<ID3D11DeviceContext>& outCtx) {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosen{};
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        levels,
        ARRAYSIZE(levels),
        D3D11_SDK_VERSION,
        &outDev,
        &chosen,
        &outCtx
    );
    if (FAILED(hr)) return false;

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(outDev.As(&mt)) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }
    return true;
}

int runSelfTest() {
    std::cout << ts3sbcap::buildSourcesJson() << "\n";

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!createD3D11Device(dev, ctx)) {
        std::cerr << "FAIL: createD3D11Device\n";
        return 1;
    }

    ts3sbcap::EncoderConfig cfg{};
    cfg.width = 1280;
    cfg.height = 720;
    cfg.fps = 30;
    cfg.bitrateKbps = 4000;
    cfg.preferHardware = true;

    std::atomic<int> encodedFrames{0};
    std::atomic<int> keyframes{0};
    std::atomic<size_t> totalBytes{0};

    ts3sbcap::H264Encoder enc;
    std::string err;
    if (!enc.init(dev.Get(), ctx.Get(), cfg, [&](ts3sbcap::EncodedPacket&& pkt) {
        encodedFrames.fetch_add(1);
        if (pkt.isKeyframe) keyframes.fetch_add(1);
        totalBytes.fetch_add(pkt.data.size());
    }, err)) {
        std::cerr << "FAIL: H264Encoder::init: " << err << "\n";
        return 1;
    }

    // Create a synthetic 1280x720 BGRA test texture and encode 15 frames.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 1280;
    td.Height = 720;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    std::vector<uint32_t> pixels(1280 * 720, 0xFF3366CC);
    D3D11_SUBRESOURCE_DATA initData{ pixels.data(), 1280 * 4, 0 };
    ComPtr<ID3D11Texture2D> testTex;
    if (FAILED(dev->CreateTexture2D(&td, &initData, &testTex))) {
        std::cerr << "FAIL: CreateTexture2D\n";
        return 1;
    }

    for (int i = 0; i < 15; ++i) {
        enc.encodeTexture(testTex.Get(), ts3sbcap::nowMonotonicUs());
        Sleep(20);
    }
    Sleep(200);
    enc.shutdown();

    // Verify libvpx VP9 (official TS6 primary video codec) and VP8 encoding on the same GPU texture.
    int vp9Frames = 0, vp9Keys = 0;
    size_t vp9Bytes = 0;
    {
        ts3sbcap::VpxEncoder vp9;
        ts3sbcap::VpxEncoderConfig vcfg{};
        vcfg.codec = ts3sbcap::VpxCodec::VP9;
        vcfg.width = 1280;
        vcfg.height = 720;
        vcfg.fps = 30;
        vcfg.bitrateKbps = 4000;
        std::string verr;
        if (!vp9.init(dev.Get(), ctx.Get(), vcfg, [&](ts3sbcap::VpxEncodedPacket&& pkt) {
            ++vp9Frames;
            if (pkt.isKeyframe) ++vp9Keys;
            vp9Bytes += pkt.data.size();
        }, verr)) {
            std::cerr << "FAIL: VpxEncoder(VP9)::init: " << verr << "\n";
            return 1;
        }
        for (int i = 0; i < 10; ++i) {
            vp9.encodeTexture(testTex.Get(), ts3sbcap::nowMonotonicUs());
        }
        vp9.shutdown();
    }

    int vp8Frames = 0, vp8Keys = 0;
    size_t vp8Bytes = 0;
    {
        ts3sbcap::VpxEncoder vp8;
        ts3sbcap::VpxEncoderConfig vcfg{};
        vcfg.codec = ts3sbcap::VpxCodec::VP8;
        vcfg.width = 1280;
        vcfg.height = 720;
        vcfg.fps = 30;
        vcfg.bitrateKbps = 4000;
        std::string verr;
        if (!vp8.init(dev.Get(), ctx.Get(), vcfg, [&](ts3sbcap::VpxEncodedPacket&& pkt) {
            ++vp8Frames;
            if (pkt.isKeyframe) ++vp8Keys;
            vp8Bytes += pkt.data.size();
        }, verr)) {
            std::cerr << "FAIL: VpxEncoder(VP8)::init: " << verr << "\n";
            return 1;
        }
        for (int i = 0; i < 10; ++i) {
            vp8.encodeTexture(testTex.Get(), ts3sbcap::nowMonotonicUs());
        }
        vp8.shutdown();
    }

    bool borderlessAllowed = false;
    std::string borderlessAccess = ts3sbcap::WgcCapture::probeBorderlessAccess(borderlessAllowed);

    // Also test a real WGC monitor capture session with IsBorderRequired(false) on primary monitor.
    bool borderlessActive = false;
    std::string borderlessSessionStatus = "skipped";
    HMONITOR hPrimary = ts3sbcap::findMonitorById("monitor:0");
    if (hPrimary) {
        ts3sbcap::WgcCapture cap;
        std::string capErr;
        if (cap.startMonitor(dev.Get(), hPrimary, true, [](ID3D11Texture2D*) {}, capErr)) {
            borderlessActive = cap.isBorderlessActive();
            borderlessSessionStatus = cap.borderlessStatus();
            Sleep(50);
            cap.stop();
        } else {
            borderlessSessionStatus = "start_failed:" + capErr;
        }
    }

    std::cout << "SELF_TEST encoder=\"" << enc.encoderName()
              << "\" hardware=" << (enc.isHardware() ? "true" : "false")
              << " frames=" << encodedFrames.load()
              << " keyframes=" << keyframes.load()
              << " bytes=" << totalBytes.load()
              << " vp9_frames=" << vp9Frames << " vp9_keys=" << vp9Keys << " vp9_bytes=" << vp9Bytes
              << " vp8_frames=" << vp8Frames << " vp8_keys=" << vp8Keys << " vp8_bytes=" << vp8Bytes
              << " borderless_access=" << borderlessAccess
              << " borderless_active=" << (borderlessActive ? "true" : "false")
              << " borderless_session=" << borderlessSessionStatus << "\n";

    if (encodedFrames.load() < 1 || keyframes.load() < 1 || vp9Frames < 1 || vp9Keys < 1 || vp8Frames < 1 || vp8Keys < 1) {
        std::cerr << "FAIL: encoder produced no frames/keyframes\n";
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    MFStartup(MF_VERSION);

    bool listSources = false;
    bool selfTest = false;
    std::string sourceType = "monitor";
    std::string sourceId = "monitor:0";
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrateKbps = 6000;
    bool hwEncode = true;
    bool borderless = true;
    std::string codecStr = "vp9";
    std::string audioModeStr = "none";
    DWORD audioPid = 0;
    DWORD excludeAudioPid = 0;

    auto parseDwordArg = [](const std::string& s) -> DWORD {
        if (s.empty() || s[0] == '-') return 0;
        char* end = nullptr;
        unsigned long v = std::strtoul(s.c_str(), &end, 10);
        if (end == s.c_str() || (end && *end != '\0')) return 0;
        return static_cast<DWORD>(v);
    };

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto nextVal = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
        };
        if (a == "--list-sources") listSources = true;
        else if (a == "--self-test") selfTest = true;
        else if (a == "--source-type") sourceType = nextVal();
        else if (a == "--source-id") sourceId = nextVal();
        else if (a == "--codec") codecStr = nextVal();
        else if (a == "--width") width = std::atoi(nextVal().c_str());
        else if (a == "--height") height = std::atoi(nextVal().c_str());
        else if (a == "--fps") fps = std::atoi(nextVal().c_str());
        else if (a == "--bitrate-kbps") bitrateKbps = std::atoi(nextVal().c_str());
        else if (a == "--hw-encode") hwEncode = (nextVal() != "0");
        else if (a == "--borderless") borderless = (nextVal() != "0");
        else if (a == "--audio-mode") audioModeStr = nextVal();
        else if (a == "--audio-pid") audioPid = parseDwordArg(nextVal());
        else if (a == "--exclude-pid") excludeAudioPid = parseDwordArg(nextVal());
    }

    if (listSources) {
        std::cout << ts3sbcap::buildSourcesJson() << "\n";
        MFShutdown();
        winrt::uninit_apartment();
        return 0;
    }

    if (selfTest) {
        int rc = runSelfTest();
        MFShutdown();
        winrt::uninit_apartment();
        return rc;
    }

    // Binary mode on stdout for T3SB frames.
    _setmode(_fileno(stdout), _O_BINARY);
    HANDLE hStdout = GetStdHandle(STD_OUTPUT_HANDLE);
    ts3sbcap::FrameWriter writer(hStdout);

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!createD3D11Device(dev, ctx)) {
        std::cerr << "Failed to initialize D3D11 device\n";
        MFShutdown();
        winrt::uninit_apartment();
        return 2;
    }

    std::atomic<bool> running{true};
    std::atomic<uint64_t> videoFramesOut{0};
    std::atomic<uint64_t> audioFramesOut{0};

    bool useH264 = (codecStr == "h264" || codecStr == "H264");
    bool useVP8 = (codecStr == "vp8" || codecStr == "VP8");
    const uint8_t vpxFrameKind = useVP8 ? ts3sbcap::kKindVideoVP8 : ts3sbcap::kKindVideoVP9;

    ts3sbcap::H264Encoder h264Encoder;
    ts3sbcap::VpxEncoder vpxEncoder;
    std::string activeEncoderName;
    bool activeHwEncoded = false;
    std::string err;

    if (useH264) {
        ts3sbcap::EncoderConfig encCfg{};
        encCfg.width = width;
        encCfg.height = height;
        encCfg.fps = fps;
        encCfg.bitrateKbps = bitrateKbps;
        encCfg.preferHardware = hwEncode;

        if (!h264Encoder.init(dev.Get(), ctx.Get(), encCfg, [&](ts3sbcap::EncodedPacket&& pkt) {
            uint8_t flags = 0;
            if (pkt.isKeyframe) flags |= ts3sbcap::kFlagKeyframe;
            if (pkt.hwEncoded) flags |= ts3sbcap::kFlagHwEncoded;
            if (!writer.writeFrame(ts3sbcap::kKindVideoH264, flags, pkt.timestampUs,
                                   pkt.data.data(), static_cast<uint32_t>(pkt.data.size()))) {
                running.store(false);
            } else {
                videoFramesOut.fetch_add(1);
            }
        }, err)) {
            std::cerr << "H264 Encoder init failed: " << err << "\n";
            MFShutdown();
            winrt::uninit_apartment();
            return 3;
        }
        activeEncoderName = h264Encoder.encoderName();
        activeHwEncoded = h264Encoder.isHardware();
    } else {
        ts3sbcap::VpxEncoderConfig vcfg{};
        vcfg.codec = useVP8 ? ts3sbcap::VpxCodec::VP8 : ts3sbcap::VpxCodec::VP9;
        vcfg.width = width;
        vcfg.height = height;
        vcfg.fps = fps;
        vcfg.bitrateKbps = bitrateKbps;

        if (!vpxEncoder.init(dev.Get(), ctx.Get(), vcfg, [&, vpxFrameKind](ts3sbcap::VpxEncodedPacket&& pkt) {
            uint8_t flags = pkt.isKeyframe ? ts3sbcap::kFlagKeyframe : 0;
            if (!writer.writeFrame(vpxFrameKind, flags, pkt.timestampUs,
                                   pkt.data.data(), static_cast<uint32_t>(pkt.data.size()))) {
                running.store(false);
            } else {
                videoFramesOut.fetch_add(1);
            }
        }, err)) {
            std::cerr << "VPX Encoder init failed: " << err << "\n";
            MFShutdown();
            winrt::uninit_apartment();
            return 3;
        }
        activeEncoderName = vpxEncoder.encoderName();
        activeHwEncoded = false;
    }

    auto shutdownEncoder = [&]() {
        if (useH264) h264Encoder.shutdown();
        else vpxEncoder.shutdown();
    };

    // Emit initial encoder telemetry frame.
    {
        std::ostringstream tel;
        tel << "{\"event\":\"started\",\"encoder\":\"" << ts3sbcap::jsonEscape(activeEncoderName)
            << "\",\"hw_encoded\":" << (activeHwEncoded ? "true" : "false")
            << ",\"codec\":\"" << (useH264 ? "h264" : (useVP8 ? "vp8" : "vp9"))
            << "\",\"width\":" << width << ",\"height\":" << height
            << ",\"fps\":" << fps << ",\"bitrate_kbps\":" << bitrateKbps << "}";
        std::string s = tel.str();
        writer.writeFrame(ts3sbcap::kKindTelemetry, 0, ts3sbcap::nowMonotonicUs(), s.data(), static_cast<uint32_t>(s.size()));
    }

    // Store latest captured texture on GPU; pacing loop encodes at target FPS.
    std::mutex texMu;
    ComPtr<ID3D11Texture2D> latestTex;
    std::atomic<uint64_t> wgcFramesIn{0};
    std::atomic<uint64_t> encAttempts{0};
    std::atomic<uint64_t> encFails{0};

    ts3sbcap::WgcCapture capture;
    auto onFrame = [&](ID3D11Texture2D* tex) {
        if (!tex || !running.load()) return;
        wgcFramesIn.fetch_add(1);
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = 0;
        td.CPUAccessFlags = 0;

        std::lock_guard<std::mutex> lk(texMu);
        if (!latestTex) {
            dev->CreateTexture2D(&td, nullptr, &latestTex);
        } else {
            D3D11_TEXTURE2D_DESC cur{};
            latestTex->GetDesc(&cur);
            if (cur.Width != td.Width || cur.Height != td.Height || cur.Format != td.Format) {
                latestTex.Reset();
                dev->CreateTexture2D(&td, nullptr, &latestTex);
            }
        }
        if (latestTex) {
            ctx->CopyResource(latestTex.Get(), tex);
        }
    };

    bool capOk = false;
    if (sourceType == "window") {
        HWND hwnd = ts3sbcap::findWindowById(sourceId);
        if (hwnd && audioModeStr == "app" && audioPid == 0) {
            GetWindowThreadProcessId(hwnd, &audioPid);
        }
        capOk = capture.startWindow(dev.Get(), hwnd, borderless, onFrame, err);
    } else {
        HMONITOR hMon = ts3sbcap::findMonitorById(sourceId);
        capOk = capture.startMonitor(dev.Get(), hMon, borderless, onFrame, err);
    }

    if (!capOk) {
        std::cerr << "Capture start failed: " << err << "\n";
        shutdownEncoder();
        MFShutdown();
        winrt::uninit_apartment();
        return 4;
    }

    // Emit capture borderless telemetry frame right after WGC session starts.
    {
        std::ostringstream tel;
        tel << "{\"event\":\"capture_started\",\"borderless_active\":"
            << (capture.isBorderlessActive() ? "true" : "false")
            << ",\"borderless_status\":\"" << ts3sbcap::jsonEscape(capture.borderlessStatus()) << "\"}";
        std::string s = tel.str();
        writer.writeFrame(ts3sbcap::kKindTelemetry, 0, ts3sbcap::nowMonotonicUs(), s.data(), static_cast<uint32_t>(s.size()));
    }

    // Start WASAPI audio capture (system or per-app process loopback) -> Opus.
    ts3sbcap::AudioCapture audio;
    ts3sbcap::AudioMode aMode = ts3sbcap::AudioMode::None;
    if (audioModeStr == "system") aMode = ts3sbcap::AudioMode::System;
    else if (audioModeStr == "app") aMode = ts3sbcap::AudioMode::App;

    if (aMode != ts3sbcap::AudioMode::None) {
        std::string aErr;
        audio.start(aMode, audioPid, excludeAudioPid, 128000, [&](const uint8_t* data, uint32_t len, uint64_t tsUs) {
            if (!running.load()) return;
            if (!writer.writeFrame(ts3sbcap::kKindAudioOpus, 0, tsUs, data, len)) {
                running.store(false);
            } else {
                audioFramesOut.fetch_add(1);
            }
        }, aErr);
    }

    // Control stdin thread (KEYFRAME / BITRATE <kbps> / STOP).
    std::thread ctrlThread([&]() {
        std::string line;
        while (running.load() && std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line == "KEYFRAME") {
                if (useH264) h264Encoder.requestKeyframe();
                else vpxEncoder.requestKeyframe();
            } else if (line.rfind("BITRATE ", 0) == 0) {
                int kbps = std::atoi(line.c_str() + 8);
                if (useH264) h264Encoder.setBitrateKbps(kbps);
                else vpxEncoder.setBitrateKbps(kbps);
            } else if (line == "STOP") {
                running.store(false);
                break;
            }
        }
        // EOF on stdin (parent backend exited) -> stop cleanly.
        running.store(false);
    });

    // Steady frame pacing loop at target FPS.
    const auto frameInterval = std::chrono::microseconds(1000000 / (std::max)(1, fps));
    auto nextTick = std::chrono::steady_clock::now();
    ComPtr<ID3D11Texture2D> snapTex;
    D3D11_TEXTURE2D_DESC snapDesc{};

    while (running.load() && !capture.isClosed()) {
        nextTick += frameInterval;
        bool hasSnap = false;
        {
            std::lock_guard<std::mutex> lk(texMu);
            if (latestTex) {
                D3D11_TEXTURE2D_DESC td{};
                latestTex->GetDesc(&td);
                if (!snapTex || snapDesc.Width != td.Width || snapDesc.Height != td.Height || snapDesc.Format != td.Format) {
                    snapTex.Reset();
                    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &snapTex)) && snapTex) {
                        snapDesc = td;
                    }
                }
                if (snapTex) {
                    ctx->CopyResource(snapTex.Get(), latestTex.Get());
                    hasSnap = true;
                }
            }
        }
        if (hasSnap) {
            encAttempts.fetch_add(1);
            bool okEnc = useH264
                ? h264Encoder.encodeTexture(snapTex.Get(), ts3sbcap::nowMonotonicUs())
                : vpxEncoder.encodeTexture(snapTex.Get(), ts3sbcap::nowMonotonicUs());
            if (!okEnc) {
                encFails.fetch_add(1);
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (nextTick > now) {
            std::this_thread::sleep_until(nextTick);
        } else {
            nextTick = now;
        }
    }

    std::cerr << "CAPTURE_STATS wgc_in=" << wgcFramesIn.load()
              << " enc_attempts=" << encAttempts.load()
              << " enc_fails=" << encFails.load()
              << " video_out=" << videoFramesOut.load()
              << " audio_out=" << audioFramesOut.load()
              << " closed=" << (capture.isClosed() ? 1 : 0) << "\n";

    running.store(false);
    if (ctrlThread.joinable()) {
        // Unblock synchronous stdin read so ctrlThread exits cleanly before destroying encoder.
        CancelSynchronousIo(static_cast<HANDLE>(ctrlThread.native_handle()));
        ctrlThread.join();
    }
    audio.stop();
    capture.stop();
    shutdownEncoder();

    MFShutdown();
    winrt::uninit_apartment();
    return 0;
}
