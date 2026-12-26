#include "h264_encoder.h"
#include "framing.h"

#include <codecapi.h>
#include <mferror.h>
#include <propvarutil.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace ts3sbcap {

using Microsoft::WRL::ComPtr;

namespace {

// Scans Annex-B H.264 buffer to check IDR (type 5) and extract SPS(7)/PPS(8) NALUs.
struct AnnexBScan {
    bool hasIdr = false;
    bool hasSps = false;
    bool hasPps = false;
    std::vector<uint8_t> spsPps;
};

AnnexBScan scanAnnexB(const uint8_t* data, size_t size) {
    AnnexBScan res{};
    size_t i = 0;
    auto findStart = [&](size_t from, size_t& scLen) -> size_t {
        for (size_t p = from; p + 3 <= size; ++p) {
            if (data[p] == 0 && data[p + 1] == 0) {
                if (data[p + 2] == 1) {
                    scLen = 3;
                    return p;
                }
                if (p + 3 < size && data[p + 2] == 0 && data[p + 3] == 1) {
                    scLen = 4;
                    return p;
                }
            }
        }
        return size;
    };

    size_t scLen = 0;
    i = findStart(0, scLen);
    while (i < size) {
        size_t nalStart = i + scLen;
        size_t nextScLen = 0;
        size_t next = findStart(nalStart, nextScLen);
        if (nalStart < next) {
            uint8_t nalType = data[nalStart] & 0x1F;
            if (nalType == 5) res.hasIdr = true;
            if (nalType == 7) {
                res.hasSps = true;
                res.spsPps.insert(res.spsPps.end(), data + i, data + next);
            }
            if (nalType == 8) {
                res.hasPps = true;
                res.spsPps.insert(res.spsPps.end(), data + i, data + next);
            }
        }
        i = next;
        scLen = nextScLen;
    }
    return res;
}

} // namespace

H264Encoder::H264Encoder() = default;

H264Encoder::~H264Encoder() {
    shutdown();
}

bool H264Encoder::init(ID3D11Device* device, ID3D11DeviceContext* ctx, const EncoderConfig& cfg,
                       OutputCallback onOutput, std::string& errOut) {
    device_ = device;
    ctx_ = ctx;
    cfg_ = cfg;
    // H.264 NV12 requires even dimensions.
    cfg_.width = (std::max)(16, cfg_.width & ~1);
    cfg_.height = (std::max)(16, cfg_.height & ~1);
    cfg_.fps = (std::max)(1, (std::min)(120, cfg_.fps));
    cfg_.bitrateKbps = (std::max)(250, (std::min)(50000, cfg_.bitrateKbps));
    onOutput_ = std::move(onOutput);

    if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&videoDevice_))) ||
        FAILED(ctx_->QueryInterface(IID_PPV_ARGS(&videoCtx_)))) {
        errOut = "D3D11 VideoDevice/VideoContext not supported on GPU";
        return false;
    }

    // Create NV12 GPU target texture for VideoProcessor output.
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
        return false;
    }

    // Create MF DXGI Device Manager for zero-copy HW MFT input.
    if (SUCCEEDED(MFCreateDXGIDeviceManager(&dxgiResetToken_, &dxgiManager_))) {
        dxgiManager_->ResetDevice(device_.Get(), dxgiResetToken_);
    }

    // Try Hardware MFT (NVIDIA NVENC / GPU hardware MFT) first, fallback to Software MFT.
    bool ok = false;
    std::string hwErr;
    if (cfg_.preferHardware) {
        if (createMft(true, hwErr) && configureMft(hwErr)) {
            ok = true;
            isHardware_ = true;
        } else {
            if (mft_) {
                ComPtr<IMFShutdown> mfShutdown;
                if (SUCCEEDED(mft_.As(&mfShutdown)) && mfShutdown) {
                    mfShutdown->Shutdown();
                }
            }
            mft_.Reset();
            codecApi_.Reset();
            eventGen_.Reset();
        }
    }

    if (!ok) {
        std::string swErr;
        if (!createMft(false, swErr) || !configureMft(swErr)) {
            errOut = "H264 MFT init failed (hw=" + hwErr + "; sw=" + swErr + ")";
            return false;
        }
        isHardware_ = false;
    }

    if (!useDxgiSamples_) {
        // Staging texture for CPU readback when feeding software MFT.
        D3D11_TEXTURE2D_DESC stgDesc = nv12Desc;
        stgDesc.Usage = D3D11_USAGE_STAGING;
        stgDesc.BindFlags = 0;
        stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateTexture2D(&stgDesc, nullptr, &nv12Staging_))) {
            errOut = "Failed to create NV12 staging texture";
            return false;
        }
    }

    if (FAILED(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
        FAILED(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
        errOut = "MFT failed to start streaming";
        return false;
    }

    running_.store(true);
    forceKeyframe_.store(true);
    if (isAsync_) {
        asyncThread_ = std::thread([this]() { asyncEventLoop(); });
    }
    return true;
}

void H264Encoder::shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        if (isAsync_ && running_.load()) {
            // Briefly allow asyncEventLoop to process final METransformHaveOutput / METransformDrainComplete.
            Sleep(20);
        } else if (!isAsync_) {
            drainOutputs(nowMonotonicUs(), false);
        }
    }
    running_.store(false);
    inputCv_.notify_all();
    if (asyncThread_.joinable()) {
        asyncThread_.join();
    }
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        ComPtr<IMFShutdown> mfShutdown;
        if (SUCCEEDED(mft_.As(&mfShutdown)) && mfShutdown) {
            mfShutdown->Shutdown();
        }
    }
    eventGen_.Reset();
    codecApi_.Reset();
    mft_.Reset();
    nv12OutView_.Reset();
    nv12Staging_.Reset();
    nv12Tex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoCtx_.Reset();
    videoDevice_.Reset();
    dxgiManager_.Reset();
    ctx_.Reset();
    device_.Reset();
}

bool H264Encoder::createMft(bool hardware, std::string& errOut) {
    MFT_REGISTER_TYPE_INFO inType{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, MFVideoFormat_H264};
    UINT32 flags = MFT_ENUM_FLAG_SORTANDFILTER |
                   (hardware ? MFT_ENUM_FLAG_HARDWARE : (MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT));

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &inType, &outType, &activates, &count);
    if (FAILED(hr) || count == 0 || !activates) {
        errOut = hardware ? "No hardware H.264 MFT found" : "No software H.264 MFT found";
        return false;
    }

    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IMFTransform> cand;
        if (SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&cand))) && cand) {
            wchar_t* name = nullptr;
            UINT32 nameLen = 0;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nameLen)) && name) {
                encoderName_ = wideToUtf8(std::wstring(name, nameLen));
                CoTaskMemFree(name);
            } else {
                encoderName_ = hardware ? "Hardware H.264 MFT" : "Software H.264 MFT";
            }
            mft_ = cand;
            break;
        }
    }

    for (UINT32 i = 0; i < count; ++i) {
        activates[i]->Release();
    }
    CoTaskMemFree(activates);

    if (!mft_) {
        errOut = "Failed to activate H.264 MFT";
        return false;
    }
    return true;
}

bool H264Encoder::configureMft(std::string& errOut) {
    isAsync_ = false;
    useDxgiSamples_ = false;

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft_->GetAttributes(&attrs)) && attrs) {
        UINT32 asyncVal = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &asyncVal)) && asyncVal != 0) {
            isAsync_ = true;
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);

        UINT32 d3d11Aware = 0;
        if (dxgiManager_ && SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11Aware)) && d3d11Aware != 0) {
            if (SUCCEEDED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                               reinterpret_cast<ULONG_PTR>(dxgiManager_.Get())))) {
                useDxgiSamples_ = true;
            }
        }
    }

    if (isAsync_) {
        if (FAILED(mft_.As(&eventGen_)) || !eventGen_) {
            errOut = "Async MFT does not expose IMFMediaEventGenerator";
            return false;
        }
    }

    // Configure low-latency WebRTC H.264 parameters via ICodecAPI before setting media types.
    if (SUCCEEDED(mft_.As(&codecApi_)) && codecApi_) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_CBR;
        codecApi_->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

        v.vt = VT_UI4;
        v.ulVal = static_cast<ULONG>(cfg_.bitrateKbps) * 1000UL;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi_->SetValue(&CODECAPI_AVLowLatencyMode, &v);

        v.vt = VT_UI4;
        v.ulVal = 0; // Zero B-frames for minimum WebRTC latency
        codecApi_->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);

        v.vt = VT_UI4;
        v.ulVal = static_cast<ULONG>(cfg_.fps * 2); // 2-second keyframe interval
        codecApi_->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
    }

    // 1. Output Media Type (H.264)
    ComPtr<IMFMediaType> outType;
    if (FAILED(MFCreateMediaType(&outType))) {
        errOut = "MFCreateMediaType(out) failed";
        return false;
    }
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(cfg_.bitrateKbps * 1000));
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(cfg_.width), static_cast<UINT32>(cfg_.height));
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(cfg_.fps), 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    HRESULT hr = mft_->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) {
        // Retry with Main profile if Base rejected (e.g., 4K60 on some MFTs)
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
        hr = mft_->SetOutputType(0, outType.Get(), 0);
        if (FAILED(hr)) {
            errOut = "MFT SetOutputType failed (hr=" + std::to_string(static_cast<uint32_t>(hr)) + ")";
            return false;
        }
    }

    // 2. Input Media Type (NV12)
    ComPtr<IMFMediaType> inType;
    if (FAILED(MFCreateMediaType(&inType))) {
        errOut = "MFCreateMediaType(in) failed";
        return false;
    }
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(cfg_.width), static_cast<UINT32>(cfg_.height));
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(cfg_.fps), 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = mft_->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) {
        errOut = "MFT SetInputType(NV12) failed (hr=" + std::to_string(static_cast<uint32_t>(hr)) + ")";
        return false;
    }

    // Re-apply low-latency bitrate after media types (some HW MFTs reset on SetOutputType).
    if (codecApi_) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = static_cast<ULONG>(cfg_.bitrateKbps) * 1000UL;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    }

    return true;
}

bool H264Encoder::initVideoProcessor(int srcW, int srcH) {
    if (vp_ && vpSrcW_ == srcW && vpSrcH_ == srcH) return true;

    vp_.Reset();
    vpEnum_.Reset();
    nv12OutView_.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = static_cast<UINT>(srcW);
    desc.InputHeight = static_cast<UINT>(srcH);
    desc.OutputWidth = static_cast<UINT>(cfg_.width);
    desc.OutputHeight = static_cast<UINT>(cfg_.height);
    desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_))) return false;
    if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outDesc{};
    outDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outDesc.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(nv12Tex_.Get(), vpEnum_.Get(), &outDesc, &nv12OutView_))) {
        return false;
    }

    // Compute aspect-preserving letterbox destination rect inside cfg_.width x cfg_.height.
    RECT srcRect{0, 0, srcW, srcH};
    double srcAspect = static_cast<double>(srcW) / static_cast<double>(srcH);
    double dstAspect = static_cast<double>(cfg_.width) / static_cast<double>(cfg_.height);
    int outW = cfg_.width;
    int outH = cfg_.height;
    int offX = 0;
    int offY = 0;
    if (srcAspect > dstAspect) {
        outH = static_cast<int>(cfg_.width / srcAspect) & ~1;
        offY = ((cfg_.height - outH) / 2) & ~1;
    } else if (srcAspect < dstAspect) {
        outW = static_cast<int>(cfg_.height * srcAspect) & ~1;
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

bool H264Encoder::convertBgraToNv12(ID3D11Texture2D* bgraTex, ID3D11Texture2D* /*dstNv12*/) {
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
    return true;
}

bool H264Encoder::encodeTexture(ID3D11Texture2D* bgraTex, uint64_t timestampUs) {
    if (!running_.load() || !bgraTex || !mft_) return false;

    // Apply live bitrate change if requested.
    int newBitrate = pendingBitrateKbps_.exchange(0);
    if (newBitrate > 0 && codecApi_) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = static_cast<ULONG>(newBitrate) * 1000UL;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    }

    // For async hardware MFT, wait briefly until MFT signals METransformNeedInput.
    bool consumedCredit = false;
    if (isAsync_) {
        std::unique_lock<std::mutex> lk(inputMu_);
        bool ready = inputCv_.wait_for(lk, std::chrono::milliseconds(100), [&]() {
            return !running_.load() || asyncNeedInputCount_ > 0;
        });
        if (!ready || !running_.load() || asyncNeedInputCount_ <= 0) {
            return true; // Drop frame cleanly without losing pending forceKeyframe_
        }
        --asyncNeedInputCount_;
        consumedCredit = true;
    }

    auto restoreCredit = [&]() {
        if (consumedCredit) {
            std::lock_guard<std::mutex> lk(inputMu_);
            ++asyncNeedInputCount_;
            inputCv_.notify_one();
            consumedCredit = false;
        }
    };

    if (!convertBgraToNv12(bgraTex, nv12Tex_.Get())) {
        restoreCredit();
        return false;
    }

    // Apply forced IDR keyframe only once we know this frame will be submitted.
    if (forceKeyframe_.exchange(false) && codecApi_) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = 1;
        codecApi_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
    }

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) { restoreCredit(); return false; }

    int64_t dur100ns = 10000000LL / cfg_.fps;
    sample->SetSampleTime(frameIndex_ * dur100ns);
    sample->SetSampleDuration(dur100ns);
    ++frameIndex_;

    if (useDxgiSamples_) {
        D3D11_TEXTURE2D_DESC desc{};
        nv12Tex_->GetDesc(&desc);
        ComPtr<ID3D11Texture2D> frameTex;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &frameTex))) { restoreCredit(); return false; }
        ctx_->CopyResource(frameTex.Get(), nv12Tex_.Get());

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), frameTex.Get(), 0, FALSE, &buf))) {
            restoreCredit();
            return false;
        }
        ComPtr<IMF2DBuffer> buf2d;
        if (SUCCEEDED(buf.As(&buf2d)) && buf2d) {
            DWORD len = 0;
            if (SUCCEEDED(buf2d->GetContiguousLength(&len))) {
                buf->SetCurrentLength(len);
            }
        }
        sample->AddBuffer(buf.Get());
    } else {
        ctx_->CopyResource(nv12Staging_.Get(), nv12Tex_.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(nv12Staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) { restoreCredit(); return false; }

        DWORD totalSize = static_cast<DWORD>(cfg_.width * cfg_.height * 3 / 2);
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateMemoryBuffer(totalSize, &buf))) {
            ctx_->Unmap(nv12Staging_.Get(), 0);
            restoreCredit();
            return false;
        }
        BYTE* dst = nullptr;
        if (SUCCEEDED(buf->Lock(&dst, nullptr, nullptr)) && dst) {
            const uint8_t* srcY = static_cast<const uint8_t*>(mapped.pData);
            for (int y = 0; y < cfg_.height; ++y) {
                std::memcpy(dst + y * cfg_.width, srcY + y * mapped.RowPitch, static_cast<size_t>(cfg_.width));
            }
            const uint8_t* srcUV = srcY + cfg_.height * mapped.RowPitch;
            uint8_t* dstUV = dst + cfg_.width * cfg_.height;
            for (int y = 0; y < cfg_.height / 2; ++y) {
                std::memcpy(dstUV + y * cfg_.width, srcUV + y * mapped.RowPitch, static_cast<size_t>(cfg_.width));
            }
            buf->Unlock();
            buf->SetCurrentLength(totalSize);
        }
        ctx_->Unmap(nv12Staging_.Get(), 0);
        sample->AddBuffer(buf.Get());
    }

    if (!submitInputSample(sample.Get())) {
        restoreCredit();
        return false;
    }

    if (!isAsync_) {
        drainOutputs(timestampUs, false);
    }
    return true;
}

bool H264Encoder::submitInputSample(IMFSample* sample) {
    HRESULT hr = mft_->ProcessInput(0, sample, 0);
    return SUCCEEDED(hr);
}

bool H264Encoder::drainOutputs(uint64_t fallbackTsUs, bool singleEvent) {
    MFT_OUTPUT_STREAM_INFO info{};
    mft_->GetOutputStreamInfo(0, &info);
    bool mftProvidesSamples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;

    for (;;) {
        MFT_OUTPUT_DATA_BUFFER outBuf{};
        outBuf.dwStreamID = 0;
        ComPtr<IMFSample> allocSample;
        if (!mftProvidesSamples) {
            if (FAILED(MFCreateSample(&allocSample))) break;
            ComPtr<IMFMediaBuffer> memBuf;
            DWORD sz = (std::max)(info.cbSize, static_cast<DWORD>(cfg_.width * cfg_.height));
            if (FAILED(MFCreateMemoryBuffer(sz, &memBuf))) break;
            allocSample->AddBuffer(memBuf.Get());
            outBuf.pSample = allocSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &outBuf, &status);
        if (outBuf.pEvents) {
            outBuf.pEvents->Release();
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            break;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> newType;
            if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &newType)) && newType) {
                mft_->SetOutputType(0, newType.Get(), 0);
            }
            if (singleEvent) break;
            continue;
        }
        if (FAILED(hr)) {
            break;
        }
        if (outBuf.pSample) {
            handleOutputSample(outBuf.pSample, fallbackTsUs);
            if (mftProvidesSamples) {
                outBuf.pSample->Release();
            }
        }
        // Per MF Async MFT contract, call ProcessOutput exactly once per METransformHaveOutput.
        if (singleEvent) {
            break;
        }
    }
    return true;
}

void H264Encoder::asyncEventLoop() {
    while (running_.load()) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = eventGen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            Sleep(1);
            continue;
        }
        if (FAILED(hr) || !ev) {
            if (!running_.load()) break;
            Sleep(2);
            continue;
        }
        MediaEventType evType = MEUnknown;
        ev->GetType(&evType);

        if (evType == METransformNeedInput) {
            std::lock_guard<std::mutex> lk(inputMu_);
            ++asyncNeedInputCount_;
            inputCv_.notify_one();
        } else if (evType == METransformHaveOutput) {
            drainOutputs(nowMonotonicUs(), true);
        } else if (evType == METransformDrainComplete) {
            break;
        }
    }
}

void H264Encoder::handleOutputSample(IMFSample* sample, uint64_t fallbackTsUs) {
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return;

    BYTE* data = nullptr;
    DWORD len = 0;
    if (FAILED(buf->Lock(&data, nullptr, &len)) || !data || len == 0) return;

    AnnexBScan scan = scanAnnexB(data, len);
    UINT32 cleanPoint = 0;
    sample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint);
    bool isKey = (cleanPoint != 0) || scan.hasIdr;

    EncodedPacket pkt{};
    pkt.isKeyframe = isKey;
    pkt.hwEncoded = isHardware_;
    pkt.timestampUs = fallbackTsUs;

    {
        std::lock_guard<std::mutex> lk(spsPpsMu_);
        if (scan.hasSps && scan.hasPps && !scan.spsPps.empty()) {
            cachedSpsPps_ = scan.spsPps;
        }
        if (isKey && (!scan.hasSps || !scan.hasPps) && !cachedSpsPps_.empty()) {
            pkt.data.reserve(cachedSpsPps_.size() + len);
            pkt.data.insert(pkt.data.end(), cachedSpsPps_.begin(), cachedSpsPps_.end());
            pkt.data.insert(pkt.data.end(), data, data + len);
        } else {
            pkt.data.assign(data, data + len);
        }
    }

    buf->Unlock();

    if (onOutput_ && !pkt.data.empty()) {
        onOutput_(std::move(pkt));
    }
}

void H264Encoder::requestKeyframe() {
    forceKeyframe_.store(true);
}

void H264Encoder::setBitrateKbps(int kbps) {
    if (kbps >= 250 && kbps <= 50000) {
        pendingBitrateKbps_.store(kbps);
    }
}

} // namespace ts3sbcap
