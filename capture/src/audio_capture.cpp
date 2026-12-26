#include "audio_capture.h"
#include "framing.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <opus.h>

#include <chrono>
#include <cstring>
#include <vector>

namespace ts3sbcap {

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kFrameSamples = 960; // 20 ms at 48 kHz

class ProcessLoopbackCompletion final : public IActivateAudioInterfaceCompletionHandler {
public:
    ProcessLoopbackCompletion() : doneEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ProcessLoopbackCompletion() { if (doneEvent_) CloseHandle(doneEvent_); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs_; if (!r) delete this; return r; }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        if (op) {
            HRESULT hrAct = E_FAIL;
            ComPtr<IUnknown> unk;
            if (SUCCEEDED(op->GetActivateResult(&hrAct, &unk)) && SUCCEEDED(hrAct) && unk) {
                hr_ = unk.As(&client_);
            } else {
                hr_ = hrAct;
            }
        }
        SetEvent(doneEvent_);
        return S_OK;
    }

    bool wait(DWORD ms) {
        return WaitForSingleObject(doneEvent_, ms) == WAIT_OBJECT_0;
    }

    HRESULT result() const { return hr_; }
    ComPtr<IAudioClient> audioClient() const { return client_; }

private:
    std::atomic<ULONG> refs_{1};
    HANDLE doneEvent_ = nullptr;
    HRESULT hr_ = E_FAIL;
    ComPtr<IAudioClient> client_;
};

bool activateSystemLoopback(ComPtr<IAudioClient>& outClient) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return false;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        return false;
    }
    return SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(outClient.GetAddressOf())));
}

bool activateProcessLoopback(DWORD pid, ComPtr<IAudioClient>& outClient) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT prop{};
    prop.vt = VT_BLOB;
    prop.blob.cbSize = sizeof(params);
    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    auto* handler = new ProcessLoopbackCompletion();
    ComPtr<IActivateAudioInterfaceAsyncOperation> asyncOp;
    HRESULT hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &prop,
        handler,
        &asyncOp
    );
    bool ok = false;
    if (SUCCEEDED(hr) && handler->wait(5000) && SUCCEEDED(handler->result())) {
        outClient = handler->audioClient();
        ok = (outClient != nullptr);
    }
    handler->Release();
    return ok;
}

} // namespace

AudioCapture::AudioCapture() = default;

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::start(AudioMode mode, DWORD targetPid, int bitrateBps, OpusCallback onOpus, std::string& errOut) {
    if (mode == AudioMode::None) return true;
    if (running_.load()) return true;

    onOpus_ = std::move(onOpus);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        errOut = "Failed to create audio stop event";
        return false;
    }

    running_.store(true);
    thread_ = std::thread([this, mode, targetPid, bitrateBps]() {
        captureLoop(mode, targetPid, bitrateBps);
    });
    return true;
}

void AudioCapture::stop() {
    running_.store(false);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
}

void AudioCapture::captureLoop(AudioMode mode, DWORD targetPid, int bitrateBps) {
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool comInitialized = SUCCEEDED(coHr);

    // Inner scope guarantees all ComPtr<IAudio*> objects release BEFORE CoUninitialize().
    {
        int opusErr = 0;
        OpusEncoder* encoder = opus_encoder_create(kSampleRate, kChannels, OPUS_APPLICATION_AUDIO, &opusErr);
        if (encoder && opusErr == OPUS_OK) {
            opus_encoder_ctl(encoder, OPUS_SET_BITRATE(bitrateBps > 0 ? bitrateBps : 128000));
            opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(1));
            opus_encoder_ctl(encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));

            ComPtr<IAudioClient> client;
            bool activated = false;
            bool useProcessLoopback = false;
            if (mode == AudioMode::App && targetPid != 0) {
                activated = activateProcessLoopback(targetPid, client);
                if (activated) {
                    useProcessLoopback = true;
                } else {
                    activated = activateSystemLoopback(client);
                }
            } else if (mode == AudioMode::System) {
                activated = activateSystemLoopback(client);
            }

            if (activated && client) {
                WAVEFORMATEX wfx{};
                wfx.wFormatTag = WAVE_FORMAT_PCM;
                wfx.nChannels = kChannels;
                wfx.nSamplesPerSec = kSampleRate;
                wfx.wBitsPerSample = 16;
                wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
                wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

                DWORD streamFlags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                                    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                if (useProcessLoopback) {
                    streamFlags |= AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
                }

                HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 400000, 0, &wfx, nullptr);
                if (FAILED(hr) && useProcessLoopback) {
                    streamFlags &= ~AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
                    useProcessLoopback = false;
                    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 400000, 0, &wfx, nullptr);
                }

                HANDLE sampleReadyEvent = nullptr;
                if (SUCCEEDED(hr) && useProcessLoopback) {
                    sampleReadyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                    if (!sampleReadyEvent || FAILED(client->SetEventHandle(sampleReadyEvent))) {
                        if (sampleReadyEvent) {
                            CloseHandle(sampleReadyEvent);
                            sampleReadyEvent = nullptr;
                        }
                        hr = E_FAIL;
                    }
                }

                ComPtr<IAudioCaptureClient> captureClient;
                if (SUCCEEDED(hr) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&captureClient))) && captureClient &&
                    SUCCEEDED(client->Start())) {

                    std::vector<int16_t> pcmAccum;
                    pcmAccum.reserve(kFrameSamples * kChannels * 4);
                    std::vector<uint8_t> opusOut(1500);
                    std::vector<int16_t> silenceFrame(kFrameSamples * kChannels, 0);
                    auto lastEmit = std::chrono::steady_clock::now();

                    while (running_.load()) {
                        if (sampleReadyEvent) {
                            HANDLE waitHandles[2] = { stopEvent_, sampleReadyEvent };
                            DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 20);
                            if (w == WAIT_OBJECT_0) break;
                        } else {
                            if (WaitForSingleObject(stopEvent_, 10) == WAIT_OBJECT_0) break;
                        }

                        UINT32 packetFrames = 0;
                        bool gotAny = false;
                        while (SUCCEEDED(captureClient->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
                            BYTE* data = nullptr;
                            UINT32 frames = 0;
                            DWORD flags = 0;
                            if (FAILED(captureClient->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                                break;
                            }
                            gotAny = true;
                            size_t sampleCount = static_cast<size_t>(frames) * kChannels;
                            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                                pcmAccum.insert(pcmAccum.end(), sampleCount, 0);
                            } else if (data) {
                                const auto* samples = reinterpret_cast<const int16_t*>(data);
                                pcmAccum.insert(pcmAccum.end(), samples, samples + sampleCount);
                            }
                            captureClient->ReleaseBuffer(frames);

                            const size_t chunkSamples = kFrameSamples * kChannels;
                            while (pcmAccum.size() >= chunkSamples) {
                                int encoded = opus_encode(
                                    encoder,
                                    pcmAccum.data(),
                                    kFrameSamples,
                                    opusOut.data(),
                                    static_cast<opus_int32>(opusOut.size())
                                );
                                if (encoded > 0 && onOpus_) {
                                    onOpus_(opusOut.data(), static_cast<uint32_t>(encoded), nowMonotonicUs());
                                    lastEmit = std::chrono::steady_clock::now();
                                }
                                pcmAccum.erase(pcmAccum.begin(), pcmAccum.begin() + static_cast<ptrdiff_t>(chunkSamples));
                            }
                        }

                        if (!gotAny) {
                            auto now = std::chrono::steady_clock::now();
                            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEmit).count() >= 20) {
                                int encoded = opus_encode(
                                    encoder,
                                    silenceFrame.data(),
                                    kFrameSamples,
                                    opusOut.data(),
                                    static_cast<opus_int32>(opusOut.size())
                                );
                                if (encoded > 0 && onOpus_) {
                                    onOpus_(opusOut.data(), static_cast<uint32_t>(encoded), nowMonotonicUs());
                                }
                                lastEmit += std::chrono::milliseconds(20);
                                if (now - lastEmit > std::chrono::milliseconds(100)) {
                                    lastEmit = now;
                                }
                            }
                        }
                    }

                    client->Stop();
                }

                if (sampleReadyEvent) CloseHandle(sampleReadyEvent);
            }
            opus_encoder_destroy(encoder);
        }
    }

    if (comInitialized) {
        CoUninitialize();
    }
}

} // namespace ts3sbcap
