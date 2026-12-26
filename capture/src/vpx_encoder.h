#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <vpx/vpx_encoder.h>
#include <vpx/vp8cx.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ts3sbcap {

enum class VpxCodec {
    VP9,
    VP8,
};

struct VpxEncoderConfig {
    VpxCodec codec = VpxCodec::VP9;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrateKbps = 6000;
};

struct VpxEncodedPacket {
    std::vector<uint8_t> data;
    uint64_t timestampUs = 0;
    bool isKeyframe = false;
};

// GPU-assisted VP9 / VP8 encoder: uses D3D11 VideoProcessor on GPU for scaling,
// aspect-preserving letterboxing, and BGRA->NV12 conversion, then encodes I420
// via libvpx (AVX2 SIMD, zero-lag CBR realtime, screen-content tuned) for 100%
// native interoperability with official TeamSpeak 6 clients.
class VpxEncoder {
public:
    using OutputCallback = std::function<void(VpxEncodedPacket&&)>;

    VpxEncoder();
    ~VpxEncoder();

    VpxEncoder(const VpxEncoder&) = delete;
    VpxEncoder& operator=(const VpxEncoder&) = delete;

    bool init(ID3D11Device* device, ID3D11DeviceContext* ctx, const VpxEncoderConfig& cfg,
              OutputCallback onOutput, std::string& errOut);
    void shutdown();

    bool encodeTexture(ID3D11Texture2D* bgraTex, uint64_t timestampUs);
    void requestKeyframe();
    void setBitrateKbps(int kbps);

    std::string encoderName() const { return encoderName_; }
    VpxCodec codec() const { return cfg_.codec; }

private:
    bool initVideoProcessor(int srcW, int srcH);
    bool convertBgraToI420(ID3D11Texture2D* bgraTex);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoCtx_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Staging_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> nv12OutView_;

    int vpSrcW_ = 0;
    int vpSrcH_ = 0;

    VpxEncoderConfig cfg_{};
    OutputCallback onOutput_;
    std::string encoderName_;

    vpx_codec_ctx_t codec_{};
    vpx_codec_enc_cfg_t vpxCfg_{};
    vpx_image_t img_{};
    bool codecInitialized_ = false;
    bool imgAllocated_ = false;

    std::atomic<bool> running_{false};
    std::atomic<bool> forceKeyframe_{true};
    std::atomic<int> pendingBitrateKbps_{0};
    int64_t frameIndex_ = 0;
};

} // namespace ts3sbcap
