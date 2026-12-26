#include "vpx_encoder.h"

#include <emmintrin.h>

#include <algorithm>
#include <cstring>
#include <thread>

namespace ts3sbcap {

using Microsoft::WRL::ComPtr;

namespace {

// Fast SSE2 de-interleave of one NV12 UV row (w bytes: U0 V0 U1 V1 ...) into separate U and V rows (w/2 bytes each).
void deinterleaveNv12Row(const uint8_t* srcUV, uint8_t* dstU, uint8_t* dstV, int width) {
    int pairs = width / 2;
    int x = 0;
    const __m128i mask = _mm_set1_epi16(0x00FF);
    for (; x + 16 <= pairs; x += 16) {
        __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(srcUV + x * 2));
        __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(srcUV + x * 2 + 16));
        __m128i u0 = _mm_and_si128(v0, mask);
        __m128i u1 = _mm_and_si128(v1, mask);
        __m128i u = _mm_packus_epi16(u0, u1);
        __m128i c0 = _mm_srli_epi16(v0, 8);
        __m128i c1 = _mm_srli_epi16(v1, 8);
        __m128i v = _mm_packus_epi16(c0, c1);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dstU + x), u);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dstV + x), v);
    }
    for (; x < pairs; ++x) {
        dstU[x] = srcUV[x * 2];
        dstV[x] = srcUV[x * 2 + 1];
    }
}

} // namespace

VpxEncoder::VpxEncoder() = default;

VpxEncoder::~VpxEncoder() {
    shutdown();
}

bool VpxEncoder::init(ID3D11Device* device, ID3D11DeviceContext* ctx, const VpxEncoderConfig& cfg,
                      OutputCallback onOutput, std::string& errOut) {
    shutdown();

    if (!device || !ctx) {
        errOut = "D3D11 device/context is null";
        return false;
    }

    device_ = device;
    ctx_ = ctx;
    cfg_ = cfg;
    cfg_.width = (std::max)(16, cfg_.width & ~1);
    cfg_.height = (std::max)(16, cfg_.height & ~1);
    cfg_.fps = (std::max)(1, (std::min)(120, cfg_.fps));
    cfg_.bitrateKbps = (std::max)(250, (std::min)(50000, cfg_.bitrateKbps));
    onOutput_ = std::move(onOutput);
    pendingBitrateKbps_.store(0);

    if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&videoDevice_))) ||
        FAILED(ctx_->QueryInterface(IID_PPV_ARGS(&videoCtx_)))) {
        errOut = "D3D11 VideoDevice/VideoContext not supported on GPU";
        shutdown();
        return false;
    }

    D3D11_TEXTURE2D_DESC nv12Desc{};
    nv12Desc.Width = static_cast<UINT>(cfg_.width);
    nv12Desc.Height = static_cast<UINT>(cfg_.height);
    nv12Desc.MipLevels = 1;
    nv12Desc.ArraySize = 1;
    nv12Desc.Format = DXGI_FORMAT_NV12;
    nv12Desc.SampleDesc.Count = 1;
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;
    nv12Desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&nv12Desc, nullptr, &nv12Tex_))) {
        errOut = "Failed to create NV12 GPU texture";
        shutdown();
        return false;
    }

    D3D11_TEXTURE2D_DESC stgDesc = nv12Desc;
    stgDesc.Usage = D3D11_USAGE_STAGING;
    stgDesc.BindFlags = 0;
    stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&stgDesc, nullptr, &nv12Staging_))) {
        errOut = "Failed to create NV12 staging texture";
        shutdown();
        return false;
    }

    vpx_codec_iface_t* iface = (cfg_.codec == VpxCodec::VP9) ? vpx_codec_vp9_cx() : vpx_codec_vp8_cx();
    if (!iface) {
        errOut = "libvpx codec interface unavailable";
        shutdown();
        return false;
    }

    vpx_codec_err_t res = vpx_codec_enc_config_default(iface, &vpxCfg_, 0);
    if (res != VPX_CODEC_OK) {
        errOut = std::string("vpx_codec_enc_config_default failed: ") + vpx_codec_err_to_string(res);
        shutdown();
        return false;
    }

    unsigned int hwThreads = std::thread::hardware_concurrency();
    if (hwThreads < 4) hwThreads = 4;
    if (hwThreads > 8) hwThreads = 8;

    vpxCfg_.g_w = static_cast<unsigned int>(cfg_.width);
    vpxCfg_.g_h = static_cast<unsigned int>(cfg_.height);
    vpxCfg_.g_timebase.num = 1;
    vpxCfg_.g_timebase.den = 90000;
    vpxCfg_.g_threads = hwThreads;
    vpxCfg_.g_pass = VPX_RC_ONE_PASS;
    vpxCfg_.g_lag_in_frames = 0;
    vpxCfg_.g_error_resilient = VPX_ERROR_RESILIENT_DEFAULT;
    vpxCfg_.g_profile = 0; // Profile 0 (8-bit 4:2:0) required by TS6 & WebRTC

    vpxCfg_.rc_end_usage = VPX_CBR;
    vpxCfg_.rc_target_bitrate = static_cast<unsigned int>(cfg_.bitrateKbps);
    vpxCfg_.rc_min_quantizer = 4;
    vpxCfg_.rc_max_quantizer = 52;
    vpxCfg_.rc_undershoot_pct = 50;
    vpxCfg_.rc_overshoot_pct = 50;
    vpxCfg_.rc_buf_sz = 1000;
    vpxCfg_.rc_buf_initial_sz = 500;
    vpxCfg_.rc_buf_optimal_sz = 600;
    vpxCfg_.rc_dropframe_thresh = 0;
    vpxCfg_.rc_resize_allowed = 0;

    vpxCfg_.kf_mode = VPX_KF_AUTO;
    vpxCfg_.kf_min_dist = 0;
    vpxCfg_.kf_max_dist = static_cast<unsigned int>(cfg_.fps * 3);

    res = vpx_codec_enc_init(&codec_, iface, &vpxCfg_, 0);
    if (res != VPX_CODEC_OK) {
        errOut = std::string("vpx_codec_enc_init failed: ") + vpx_codec_err_to_string(res);
        shutdown();
        return false;
    }
    codecInitialized_ = true;

    vpx_codec_control(&codec_, VP8E_SET_ENABLEAUTOALTREF, 0);

    if (cfg_.codec == VpxCodec::VP9) {
        int cpuUsed = (cfg_.width > 1920 || cfg_.height > 1080) ? 9 : 8;
        int tileCols = (cfg_.width > 1920) ? 3 : 2; // log2 tile columns (4 tiles at 1080p, 8 at 1440p/4K)
        vpx_codec_control(&codec_, VP8E_SET_CPUUSED, cpuUsed);
        vpx_codec_control(&codec_, VP9E_SET_TUNE_CONTENT, VP9E_CONTENT_SCREEN);
        vpx_codec_control(&codec_, VP9E_SET_ROW_MT, 1);
        vpx_codec_control(&codec_, VP9E_SET_TILE_COLUMNS, tileCols);
        vpx_codec_control(&codec_, VP9E_SET_FRAME_PARALLEL_DECODING, 1);
        vpx_codec_control(&codec_, VP9E_SET_AQ_MODE, 3);
        vpx_codec_control(&codec_, VP9E_SET_NOISE_SENSITIVITY, 0);
        vpx_codec_control(&codec_, VP8E_SET_STATIC_THRESHOLD, 1);
        vpx_codec_control(&codec_, VP8E_SET_MAX_INTRA_BITRATE_PCT, 300);
        encoderName_ = "libvpx VP9 (D3D11 GPU Scaling)";
    } else {
        int cpuUsed = (cfg_.width > 1920 || cfg_.height > 1080) ? -8 : -6;
        vpx_codec_control(&codec_, VP8E_SET_CPUUSED, cpuUsed);
        vpx_codec_control(&codec_, VP8E_SET_SCREEN_CONTENT_MODE, 2);
        vpx_codec_control(&codec_, VP8E_SET_TOKEN_PARTITIONS, VP8_FOUR_TOKENPARTITION);
        vpx_codec_control(&codec_, VP8E_SET_NOISE_SENSITIVITY, 0);
        vpx_codec_control(&codec_, VP8E_SET_STATIC_THRESHOLD, 1);
        vpx_codec_control(&codec_, VP8E_SET_MAX_INTRA_BITRATE_PCT, 300);
        encoderName_ = "libvpx VP8 (D3D11 GPU Scaling)";
    }

    if (!vpx_img_alloc(&img_, VPX_IMG_FMT_I420, static_cast<unsigned int>(cfg_.width),
                       static_cast<unsigned int>(cfg_.height), 32)) {
        errOut = "vpx_img_alloc(I420) failed";
        shutdown();
        return false;
    }
    imgAllocated_ = true;
    frameIndex_ = 0;
    forceKeyframe_.store(true);
    running_.store(true);
    return true;
}

void VpxEncoder::shutdown() {
    running_.store(false);
    pendingBitrateKbps_.store(0);
    if (codecInitialized_) {
        vpx_codec_destroy(&codec_);
        codecInitialized_ = false;
    }
    if (imgAllocated_) {
        vpx_img_free(&img_);
        imgAllocated_ = false;
    }
    nv12OutView_.Reset();
    nv12Staging_.Reset();
    nv12Tex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoCtx_.Reset();
    videoDevice_.Reset();
    ctx_.Reset();
    device_.Reset();
    vpSrcW_ = 0;
    vpSrcH_ = 0;
}

bool VpxEncoder::initVideoProcessor(int srcW, int srcH) {
    if (vp_ && nv12OutView_ && vpSrcW_ == srcW && vpSrcH_ == srcH) return true;

    vp_.Reset();
    vpEnum_.Reset();
    nv12OutView_.Reset();
    vpSrcW_ = 0;
    vpSrcH_ = 0;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = static_cast<UINT>(srcW);
    desc.InputHeight = static_cast<UINT>(srcH);
    desc.OutputWidth = static_cast<UINT>(cfg_.width);
    desc.OutputHeight = static_cast<UINT>(cfg_.height);
    desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_))) return false;
    if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) {
        vpEnum_.Reset();
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outDesc{};
    outDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outDesc.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(nv12Tex_.Get(), vpEnum_.Get(), &outDesc, &nv12OutView_))) {
        vp_.Reset();
        vpEnum_.Reset();
        return false;
    }

    RECT srcRect{0, 0, srcW, srcH};
    double srcAspect = static_cast<double>(srcW) / static_cast<double>(srcH);
    double dstAspect = static_cast<double>(cfg_.width) / static_cast<double>(cfg_.height);
    int outW = cfg_.width;
    int outH = cfg_.height;
    int offX = 0;
    int offY = 0;
    if (srcAspect > dstAspect) {
        outH = (std::max)(2, (std::min)(cfg_.height, static_cast<int>(cfg_.width / srcAspect) & ~1));
        offY = ((cfg_.height - outH) / 2) & ~1;
    } else if (srcAspect < dstAspect) {
        outW = (std::max)(2, (std::min)(cfg_.width, static_cast<int>(cfg_.height * srcAspect) & ~1));
        offX = ((cfg_.width - outW) / 2) & ~1;
    }
    RECT dstRect{offX, offY, offX + outW, offY + outH};

    D3D11_VIDEO_COLOR bg{};
    bg.RGBA = {0.0f, 0.0f, 0.0f, 1.0f};
    videoCtx_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), FALSE, &bg);
    videoCtx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &srcRect);
    videoCtx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dstRect);
    videoCtx_->VideoProcessorSetOutputTargetRect(vp_.Get(), FALSE, nullptr);

    vpSrcW_ = srcW;
    vpSrcH_ = srcH;
    return true;
}

bool VpxEncoder::convertBgraToI420(ID3D11Texture2D* bgraTex) {
    D3D11_TEXTURE2D_DESC td{};
    bgraTex->GetDesc(&td);
    if (td.Width == 0 || td.Height == 0) return false;
    if (!initVideoProcessor(static_cast<int>(td.Width), static_cast<int>(td.Height))) return false;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inDesc{};
    inDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inDesc.Texture2D.MipSlice = 0;
    ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(bgraTex, vpEnum_.Get(), &inDesc, &inView))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inView.Get();

    if (FAILED(videoCtx_->VideoProcessorBlt(vp_.Get(), nv12OutView_.Get(), 0, 1, &stream))) {
        return false;
    }

    ctx_->CopyResource(nv12Staging_.Get(), nv12Tex_.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx_->Map(nv12Staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }
    if (!mapped.pData || mapped.RowPitch < static_cast<UINT>(cfg_.width)) {
        ctx_->Unmap(nv12Staging_.Get(), 0);
        return false;
    }

    const uint8_t* srcY = static_cast<const uint8_t*>(mapped.pData);
    uint8_t* dstY = img_.planes[VPX_PLANE_Y];
    const size_t dstYStride = static_cast<size_t>(img_.stride[VPX_PLANE_Y]);
    for (int y = 0; y < cfg_.height; ++y) {
        std::memcpy(dstY + static_cast<size_t>(y) * dstYStride,
                    srcY + static_cast<size_t>(y) * mapped.RowPitch,
                    static_cast<size_t>(cfg_.width));
    }

    const uint8_t* srcUV = srcY + static_cast<size_t>(cfg_.height) * mapped.RowPitch;
    uint8_t* dstU = img_.planes[VPX_PLANE_U];
    uint8_t* dstV = img_.planes[VPX_PLANE_V];
    const size_t dstUStride = static_cast<size_t>(img_.stride[VPX_PLANE_U]);
    const size_t dstVStride = static_cast<size_t>(img_.stride[VPX_PLANE_V]);
    for (int y = 0; y < cfg_.height / 2; ++y) {
        deinterleaveNv12Row(
            srcUV + static_cast<size_t>(y) * mapped.RowPitch,
            dstU + static_cast<size_t>(y) * dstUStride,
            dstV + static_cast<size_t>(y) * dstVStride,
            cfg_.width
        );
    }

    ctx_->Unmap(nv12Staging_.Get(), 0);
    return true;
}

bool VpxEncoder::encodeTexture(ID3D11Texture2D* bgraTex, uint64_t timestampUs) {
    if (!running_.load() || !codecInitialized_ || !bgraTex) return false;

    int newBitrate = pendingBitrateKbps_.exchange(0);
    if (newBitrate > 0) {
        const unsigned int prevBitrate = vpxCfg_.rc_target_bitrate;
        vpxCfg_.rc_target_bitrate = static_cast<unsigned int>(newBitrate);
        if (vpx_codec_enc_config_set(&codec_, &vpxCfg_) != VPX_CODEC_OK) {
            vpxCfg_.rc_target_bitrate = prevBitrate;
        }
    }

    if (!convertBgraToI420(bgraTex)) {
        return false;
    }

    vpx_enc_frame_flags_t flags = 0;
    const bool wantedKF = forceKeyframe_.exchange(false);
    if (wantedKF) {
        flags |= VPX_EFLAG_FORCE_KF;
    }

    unsigned long dur90k = static_cast<unsigned long>(90000 / cfg_.fps);
    if (dur90k == 0) dur90k = 1500;
    vpx_codec_pts_t pts = frameIndex_ * static_cast<int64_t>(dur90k);
    ++frameIndex_;

    vpx_codec_err_t res = vpx_codec_encode(&codec_, &img_, pts, dur90k, flags, VPX_DL_REALTIME);
    if (res != VPX_CODEC_OK) {
        if (wantedKF) {
            forceKeyframe_.store(true);
        }
        return false;
    }

    vpx_codec_iter_t iter = nullptr;
    const vpx_codec_cx_pkt_t* pkt = nullptr;
    while ((pkt = vpx_codec_get_cx_data(&codec_, &iter)) != nullptr) {
        if (pkt->kind == VPX_CODEC_CX_FRAME_PKT && pkt->data.frame.buf && pkt->data.frame.sz > 0) {
            if ((pkt->data.frame.flags & VPX_FRAME_IS_INVISIBLE) != 0) {
                continue;
            }
            VpxEncodedPacket out{};
            out.isKeyframe = (pkt->data.frame.flags & VPX_FRAME_IS_KEY) != 0;
            out.timestampUs = timestampUs;
            const auto* bytes = static_cast<const uint8_t*>(pkt->data.frame.buf);
            out.data.assign(bytes, bytes + pkt->data.frame.sz);
            if (onOutput_) {
                onOutput_(std::move(out));
            }
        }
    }
    return true;
}

void VpxEncoder::requestKeyframe() {
    forceKeyframe_.store(true);
}

void VpxEncoder::setBitrateKbps(int kbps) {
    if (kbps >= 250 && kbps <= 50000) {
        pendingBitrateKbps_.store(kbps);
    }
}

} // namespace ts3sbcap
