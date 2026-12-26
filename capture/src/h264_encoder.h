#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ts3sbcap {

struct EncoderConfig {
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrateKbps = 6000;
    bool preferHardware = true;
};

struct EncodedPacket {
    std::vector<uint8_t> data;
    bool isKeyframe = false;
    bool hwEncoded = false;
    uint64_t timestampUs = 0;
};

// D3D11 GPU BGRA->NV12 VideoProcessor + Media Foundation H.264 MFT (NVIDIA NVENC hardware with SW fallback).
class H264Encoder {
public:
    using OutputCallback = std::function<void(EncodedPacket&&)>;

    H264Encoder();
    ~H264Encoder();

    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    bool init(ID3D11Device* device, ID3D11DeviceContext* ctx, const EncoderConfig& cfg,
              OutputCallback onOutput, std::string& errOut);
    void shutdown();

    // Accepts a BGRA D3D11 texture (any size), GPU-scales/converts to NV12, and feeds encoder.
    bool encodeTexture(ID3D11Texture2D* bgraTex, uint64_t timestampUs);

    void requestKeyframe();
    void setBitrateKbps(int kbps);

    bool isHardware() const { return isHardware_; }
    const std::string& encoderName() const { return encoderName_; }

private:
    bool initVideoProcessor(int srcW, int srcH);
    bool convertBgraToNv12(ID3D11Texture2D* bgraTex, ID3D11Texture2D* dstNv12);
    bool createMft(bool hardware, std::string& errOut);
    bool configureMft(std::string& errOut);
    bool submitInputSample(IMFSample* sample);
    bool drainOutputs(uint64_t fallbackTsUs, bool singleEvent);
    void asyncEventLoop();
    void handleOutputSample(IMFSample* sample, uint64_t fallbackTsUs);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    UINT dxgiResetToken_ = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoCtx_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    int vpSrcW_ = 0;
    int vpSrcH_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> nv12OutView_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Staging_; // used only for SW MFT fallback

    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    Microsoft::WRL::ComPtr<ICodecAPI> codecApi_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> eventGen_;

    EncoderConfig cfg_{};
    OutputCallback onOutput_;
    bool isHardware_ = false;
    bool isAsync_ = false;
    bool useDxgiSamples_ = false;
    std::string encoderName_;

    std::atomic<bool> running_{false};
    std::atomic<bool> forceKeyframe_{false};
    std::atomic<int> pendingBitrateKbps_{0};

    std::mutex inputMu_;
    std::condition_variable inputCv_;
    int asyncNeedInputCount_ = 0;
    std::thread asyncThread_;

    std::mutex spsPpsMu_;
    std::vector<uint8_t> cachedSpsPps_;
    int64_t frameIndex_ = 0;
};

} // namespace ts3sbcap
