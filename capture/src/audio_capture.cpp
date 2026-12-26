#include "audio_capture.h"
#include "framing.h"

#include <TlHelp32.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <opus.h>

#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ts3sbcap {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kFrameSamples = 960; // 20 ms at 48 kHz

class ProcessLoopbackCompletion final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    ProcessLoopbackCompletion() : doneEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ProcessLoopbackCompletion() override {
        if (doneEvent_) CloseHandle(doneEvent_);
    }

    bool valid() const { return doneEvent_ != nullptr; }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        if (op) {
            HRESULT hrAct = E_FAIL;
            ComPtr<IUnknown> unk;
            HRESULT hrGet = op->GetActivateResult(&hrAct, &unk);
            if (FAILED(hrGet)) {
                hr_ = hrGet;
            } else if (FAILED(hrAct)) {
                hr_ = hrAct;
            } else if (!unk) {
                hr_ = E_POINTER;
            } else {
                hr_ = unk.As(&client_);
            }
        }
        if (doneEvent_) {
            SetEvent(doneEvent_);
        }
        return S_OK;
    }

    // Returns WAIT_OBJECT_0 if activation completed, WAIT_OBJECT_0 + 1 if stopEvent signaled,
    // or WAIT_TIMEOUT / WAIT_FAILED.
    DWORD wait(HANDLE stopEvent, DWORD ms) const {
        if (!doneEvent_) return WAIT_FAILED;
        if (stopEvent) {
            HANDLE handles[2] = { doneEvent_, stopEvent };
            return WaitForMultipleObjects(2, handles, FALSE, ms);
        }
        return WaitForSingleObject(doneEvent_, ms);
    }

    HRESULT result() const { return hr_; }
    ComPtr<IAudioClient> audioClient() const { return client_; }

private:
    HANDLE doneEvent_ = nullptr;
    HRESULT hr_ = E_FAIL;
    ComPtr<IAudioClient> client_;
};

struct OpenAudioResult {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> captureClient;
    HANDLE sampleReadyEvent = nullptr;

    void reset() {
        // Always release WASAPI COM interfaces before closing the event handle set via SetEventHandle().
        captureClient.Reset();
        client.Reset();
        if (sampleReadyEvent) {
            CloseHandle(sampleReadyEvent);
            sampleReadyEvent = nullptr;
        }
    }

    ~OpenAudioResult() { reset(); }
};

bool getProcessCreationTime(DWORD pid, ULONGLONG& outCreationTime) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) {
        return false;
    }
    FILETIME createFt{}, exitFt{}, kernelFt{}, userFt{};
    BOOL ok = GetProcessTimes(hProc, &createFt, &exitFt, &kernelFt, &userFt);
    CloseHandle(hProc);
    if (!ok) {
        return false;
    }
    ULARGE_INTEGER ui{};
    ui.LowPart = createFt.dwLowDateTime;
    ui.HighPart = createFt.dwHighDateTime;
    outCreationTime = ui.QuadPart;
    return true;
}

bool activateSystemLoopback(ComPtr<IAudioClient>& outClient, HRESULT& outHr) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    outHr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(outHr)) {
        return false;
    }
    ComPtr<IMMDevice> device;
    outHr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(outHr)) {
        return false;
    }
    outHr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(outClient.GetAddressOf()));
    return SUCCEEDED(outHr) && outClient != nullptr;
}

bool activateProcessLoopback(
    DWORD pid,
    PROCESS_LOOPBACK_MODE loopbackMode,
    HANDLE stopEvent,
    ComPtr<IAudioClient>& outClient,
    HRESULT& outHr,
    bool& outStopped
) {
    outStopped = false;
    auto handler = Make<ProcessLoopbackCompletion>();
    if (!handler || !handler->valid()) {
        outHr = E_OUTOFMEMORY;
        return false;
    }

    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = loopbackMode;

    PROPVARIANT prop{};
    prop.vt = VT_BLOB;
    prop.blob.cbSize = sizeof(params);
    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    ComPtr<IActivateAudioInterfaceAsyncOperation> asyncOp;
    HRESULT hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &prop,
        handler.Get(),
        &asyncOp
    );
    if (FAILED(hr)) {
        outHr = hr;
        return false;
    }

    DWORD waitRc = handler->wait(stopEvent, 5000);
    if (waitRc == WAIT_OBJECT_0 + 1) {
        outStopped = true;
        outHr = HRESULT_FROM_WIN32(ERROR_CANCELLED);
        return false;
    }
    if (waitRc != WAIT_OBJECT_0) {
        outHr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        return false;
    }

    outHr = handler->result();
    if (FAILED(outHr)) {
        return false;
    }
    outClient = handler->audioClient();
    if (!outClient) {
        outHr = E_POINTER;
        return false;
    }
    return true;
}

// Activates and initializes a Windows 10 (20348+) / Windows 11 Process Loopback IAudioClient
// (either INCLUDE or EXCLUDE target process tree).
// Uses a fresh IAudioClient for each initialization strategy so a failed Initialize() never
// taints a subsequent fallback attempt, and releases COM interfaces before closing event handles.
bool openProcessLoopback(
    DWORD pid,
    PROCESS_LOOPBACK_MODE loopbackMode,
    const WAVEFORMATEX& wfx,
    HANDLE stopEvent,
    OpenAudioResult& out,
    HRESULT& outHr,
    bool& outStopped
) {
    struct InitAttempt {
        DWORD flags;
        REFERENCE_TIME bufferDuration;
        bool useEvent;
    };

    // Attempt 1 matches Microsoft's official ApplicationLoopback sample (no AUTOCONVERTPCM, 0 buffer).
    // Attempts 2-3 provide compatibility fallbacks if an audio stack build requires explicit conversion/polling.
    constexpr InitAttempt kAttempts[] = {
        {
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            0,
            true,
        },
        {
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            400000,
            true,
        },
        {
            AUDCLNT_STREAMFLAGS_LOOPBACK |
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            400000,
            false,
        },
    };

    outHr = E_FAIL;
    outStopped = false;
    for (const auto& attempt : kAttempts) {
        out.reset();
        ComPtr<IAudioClient> client;
        HRESULT hrAct = E_FAIL;
        if (!activateProcessLoopback(pid, loopbackMode, stopEvent, client, hrAct, outStopped)) {
            outHr = hrAct;
            return false; // Activation itself failed or stop requested; no point retrying flags.
        }

        HRESULT hr = client->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            attempt.flags,
            attempt.bufferDuration,
            0,
            &wfx,
            nullptr
        );
        if (FAILED(hr)) {
            outHr = hr;
            continue;
        }

        HANDLE ev = nullptr;
        if (attempt.useEvent) {
            ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!ev) {
                outHr = HRESULT_FROM_WIN32(GetLastError());
                continue;
            }
            hr = client->SetEventHandle(ev);
            if (FAILED(hr)) {
                client.Reset();
                CloseHandle(ev);
                outHr = hr;
                continue;
            }
        }

        ComPtr<IAudioCaptureClient> capClient;
        hr = client->GetService(IID_PPV_ARGS(&capClient));
        if (FAILED(hr) || !capClient) {
            capClient.Reset();
            client.Reset();
            if (ev) CloseHandle(ev);
            outHr = FAILED(hr) ? hr : E_NOINTERFACE;
            continue;
        }

        hr = client->Start();
        if (FAILED(hr)) {
            capClient.Reset();
            client.Reset();
            if (ev) CloseHandle(ev);
            outHr = hr;
            continue;
        }

        out.client = std::move(client);
        out.captureClient = std::move(capClient);
        out.sampleReadyEvent = ev;
        outHr = S_OK;
        return true;
    }
    return false;
}

bool openSystemLoopback(const WAVEFORMATEX& wfx, OpenAudioResult& out, HRESULT& outHr) {
    out.reset();
    ComPtr<IAudioClient> client;
    if (!activateSystemLoopback(client, outHr)) {
        return false;
    }

    const DWORD streamFlags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                              AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                              AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 400000, 0, &wfx, nullptr);
    if (FAILED(hr)) {
        outHr = hr;
        return false;
    }

    ComPtr<IAudioCaptureClient> capClient;
    hr = client->GetService(IID_PPV_ARGS(&capClient));
    if (FAILED(hr) || !capClient) {
        outHr = FAILED(hr) ? hr : E_NOINTERFACE;
        return false;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        outHr = hr;
        return false;
    }

    out.client = std::move(client);
    out.captureClient = std::move(capClient);
    out.sampleReadyEvent = nullptr;
    outHr = S_OK;
    return true;
}

HANDLE createHighResTimer() {
    HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!t) {
        t = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    return t;
}

void armRelativeTimerMs(HANDLE timer, int64_t delayMs) {
    if (!timer) return;
    if (delayMs < 1) delayMs = 1;
    LARGE_INTEGER due{};
    due.QuadPart = -delayMs * 10000LL; // 100-nanosecond intervals, negative = relative
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
}

bool isDeviceRecoveryError(HRESULT hr) {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED ||
           hr == AUDCLNT_E_SERVICE_NOT_RUNNING ||
           hr == AUDCLNT_E_RESOURCES_INVALIDATED;
}

} // namespace

AudioCapture::AudioCapture() = default;

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::isPidInProcessTree(DWORD candidatePid, DWORD rootPid) {
    if (candidatePid == 0 || rootPid == 0) {
        return false;
    }
    if (candidatePid == rootPid) {
        return true;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }

    std::unordered_map<DWORD, DWORD> parentByPid;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            parentByPid[pe.th32ProcessID] = pe.th32ParentProcessID;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    std::unordered_set<DWORD> visited;
    DWORD cur = candidatePid;
    ULONGLONG curCreateTime = 0;
    bool hasCurTime = getProcessCreationTime(cur, curCreateTime);

    for (int depth = 0; depth < 64; ++depth) {
        auto it = parentByPid.find(cur);
        if (it == parentByPid.end()) {
            return false;
        }
        DWORD parent = it->second;
        if (parent == 0 || parent == cur) {
            return false;
        }
        // Guard against Windows PID reuse: a genuine parent must have started no later than its child.
        ULONGLONG parentCreateTime = 0;
        bool hasParentTime = getProcessCreationTime(parent, parentCreateTime);
        if (hasCurTime && hasParentTime && parentCreateTime > curCreateTime) {
            return false;
        }
        if (parent == rootPid) {
            return true;
        }
        if (!visited.insert(parent).second) {
            return false;
        }
        cur = parent;
        curCreateTime = parentCreateTime;
        hasCurTime = hasParentTime;
    }
    return false;
}

bool AudioCapture::start(
    AudioMode mode,
    DWORD targetPid,
    DWORD excludePid,
    int bitrateBps,
    OpusCallback onOpus,
    std::string& errOut
) {
    if (mode == AudioMode::None) return true;
    if (running_.load()) return true;

    onOpus_ = std::move(onOpus);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        errOut = "Failed to create audio stop event";
        return false;
    }

    running_.store(true);
    thread_ = std::thread([this, mode, targetPid, excludePid, bitrateBps]() {
        captureLoop(mode, targetPid, excludePid, bitrateBps);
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

void AudioCapture::captureLoop(AudioMode mode, DWORD targetPid, DWORD excludePid, int bitrateBps) {
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool comInitialized = SUCCEEDED(coHr);

    DWORD mmcssTaskIndex = 0;
    HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);

    // Inner scope guarantees all ComPtr<IAudio*> objects release BEFORE CoUninitialize().
    {
        int opusErr = 0;
        OpusEncoder* encoder = opus_encoder_create(kSampleRate, kChannels, OPUS_APPLICATION_AUDIO, &opusErr);
        if (encoder && opusErr == OPUS_OK) {
            opus_encoder_ctl(encoder, OPUS_SET_BITRATE(bitrateBps > 0 ? bitrateBps : 128000));
            opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(1));
            opus_encoder_ctl(encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));

            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_PCM;
            wfx.nChannels = kChannels;
            wfx.nSamplesPerSec = kSampleRate;
            wfx.wBitsPerSample = 16;
            wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
            wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

            OpenAudioResult audioOut;
            bool opened = false;
            bool silenceOnly = false;
            bool stoppedDuringOpen = false;
            std::string activeMode = "none";
            HRESULT lastHr = S_OK;

            auto tryOpenCapture = [&]() -> bool {
                audioOut.reset();
                opened = false;
                silenceOnly = false;
                stoppedDuringOpen = false;
                lastHr = S_OK;

                if (mode == AudioMode::App && targetPid != 0) {
                    const bool targetInExcludedTree = (excludePid != 0 && isPidInProcessTree(targetPid, excludePid));
                    const bool excludedInTargetTree = (excludePid != 0 && isPidInProcessTree(excludePid, targetPid));
                    if (targetInExcludedTree || excludedInTargetTree) {
                        // Sharing TeamSpeak 3 itself, our viewer window, or an ancestor of TS3 (e.g. explorer.exe)
                        // with INCLUDE_TARGET_PROCESS_TREE would capture TS3 voice and cause an echo loop.
                        silenceOnly = true;
                        activeMode = targetInExcludedTree ? "suppressed_excluded_tree" : "suppressed_ancestor_of_ts3";
                    } else if (openProcessLoopback(targetPid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE, wfx,
                                                   stopEvent_, audioOut, lastHr, stoppedDuringOpen)) {
                        opened = true;
                        activeMode = "process_loopback_include";
                    } else if (!stoppedDuringOpen) {
                        // Do not silently fall back to full system audio in App mode (avoids leaking other apps or TS3 voice).
                        silenceOnly = true;
                        activeMode = "app_include_failed_silence";
                        std::cerr << "AUDIO_CAPTURE include_failed target_pid=" << targetPid
                                  << " hr=0x" << std::hex << static_cast<unsigned long>(lastHr) << std::dec
                                  << " fallback=silence\n";
                    }
                } else if (mode == AudioMode::System || mode == AudioMode::App) {
                    if (excludePid != 0) {
                        if (openProcessLoopback(excludePid, PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE, wfx,
                                                stopEvent_, audioOut, lastHr, stoppedDuringOpen)) {
                            opened = true;
                            activeMode = "process_loopback_exclude";
                        } else if (!stoppedDuringOpen) {
                            std::cerr << "AUDIO_CAPTURE exclude_failed exclude_pid=" << excludePid
                                      << " hr=0x" << std::hex << static_cast<unsigned long>(lastHr) << std::dec
                                      << " fallback=system_loopback_unfiltered\n";
                            if (openSystemLoopback(wfx, audioOut, lastHr)) {
                                opened = true;
                                activeMode = "system_loopback_unfiltered_fallback";
                            } else {
                                silenceOnly = true;
                                activeMode = "open_failed_silence";
                            }
                        }
                    } else if (openSystemLoopback(wfx, audioOut, lastHr)) {
                        opened = true;
                        activeMode = "system_loopback_unfiltered";
                    } else {
                        silenceOnly = true;
                        activeMode = "open_failed_silence";
                    }
                }

                std::cerr << "AUDIO_CAPTURE mode=" << activeMode
                          << " target_pid=" << targetPid
                          << " exclude_pid=" << excludePid
                          << " opened=" << (opened ? 1 : 0)
                          << " silence_only=" << (silenceOnly ? 1 : 0)
                          << " hr=0x" << std::hex << static_cast<unsigned long>(lastHr) << std::dec << "\n";
                return opened;
            };

            tryOpenCapture();

            HANDLE paceTimer = createHighResTimer();
            std::vector<uint8_t> opusOut(1500);
            std::vector<int16_t> silenceFrame(kFrameSamples * kChannels, 0);
            const size_t chunkSamples = static_cast<size_t>(kFrameSamples) * kChannels;

            auto emitOpusFrame = [&](const int16_t* pcmSamples) {
                int encoded = opus_encode(
                    encoder,
                    pcmSamples,
                    kFrameSamples,
                    opusOut.data(),
                    static_cast<opus_int32>(opusOut.size())
                );
                if (encoded > 0 && onOpus_) {
                    onOpus_(opusOut.data(), static_cast<uint32_t>(encoded), nowMonotonicUs());
                }
            };

            if (!stoppedDuringOpen && running_.load()) {
                if (silenceOnly || !opened) {
                    auto nextEmit = std::chrono::steady_clock::now();
                    while (running_.load()) {
                        auto now = std::chrono::steady_clock::now();
                        int burst = 0;
                        while (now >= nextEmit && burst < 5 && running_.load()) {
                            emitOpusFrame(silenceFrame.data());
                            nextEmit += std::chrono::milliseconds(20);
                            ++burst;
                        }
                        if (now - nextEmit > std::chrono::milliseconds(100)) {
                            nextEmit = now + std::chrono::milliseconds(20);
                        }
                        auto waitDurUs = std::chrono::duration_cast<std::chrono::microseconds>(nextEmit - now).count();
                        if (waitDurUs > 0) {
                            int64_t waitDurMs = (waitDurUs + 999) / 1000;
                            if (paceTimer) {
                                armRelativeTimerMs(paceTimer, waitDurMs);
                                HANDLE waitHandles[2] = { stopEvent_, paceTimer };
                                if (WaitForMultipleObjects(2, waitHandles, FALSE, static_cast<DWORD>(waitDurMs + 5)) == WAIT_OBJECT_0) {
                                    break;
                                }
                            } else if (WaitForSingleObject(stopEvent_, static_cast<DWORD>(waitDurMs)) == WAIT_OBJECT_0) {
                                break;
                            }
                        } else if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) {
                            break;
                        }
                    }
                } else {
                    std::vector<int16_t> pcmAccum;
                    pcmAccum.reserve(chunkSamples * 4);
                    auto lastEmit = std::chrono::steady_clock::now();
                    auto lastReopenTry = std::chrono::steady_clock::now();

                    while (running_.load()) {
                        if (audioOut.sampleReadyEvent) {
                            if (paceTimer) {
                                armRelativeTimerMs(paceTimer, 20);
                                HANDLE waitHandles[3] = { stopEvent_, audioOut.sampleReadyEvent, paceTimer };
                                DWORD w = WaitForMultipleObjects(3, waitHandles, FALSE, 25);
                                if (w == WAIT_OBJECT_0) break;
                            } else {
                                HANDLE waitHandles[2] = { stopEvent_, audioOut.sampleReadyEvent };
                                DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 20);
                                if (w == WAIT_OBJECT_0) break;
                            }
                        } else if (paceTimer) {
                            armRelativeTimerMs(paceTimer, audioOut.captureClient ? 10 : 20);
                            HANDLE waitHandles[2] = { stopEvent_, paceTimer };
                            if (WaitForMultipleObjects(2, waitHandles, FALSE, 25) == WAIT_OBJECT_0) break;
                        } else {
                            if (WaitForSingleObject(stopEvent_, audioOut.captureClient ? 10 : 20) == WAIT_OBJECT_0) break;
                        }

                        UINT32 packetFrames = 0;
                        bool gotAny = false;
                        bool needReopen = false;

                        while (running_.load() && audioOut.captureClient) {
                            HRESULT hrNext = audioOut.captureClient->GetNextPacketSize(&packetFrames);
                            if (FAILED(hrNext)) {
                                if (isDeviceRecoveryError(hrNext)) {
                                    std::cerr << "AUDIO_CAPTURE device_lost hr=0x"
                                              << std::hex << static_cast<unsigned long>(hrNext) << std::dec << "\n";
                                    needReopen = true;
                                }
                                break;
                            }
                            if (packetFrames == 0) {
                                break;
                            }

                            BYTE* data = nullptr;
                            UINT32 frames = 0;
                            DWORD flags = 0;
                            HRESULT hrBuf = audioOut.captureClient->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                            if (FAILED(hrBuf)) {
                                if (isDeviceRecoveryError(hrBuf)) {
                                    std::cerr << "AUDIO_CAPTURE device_lost hr=0x"
                                              << std::hex << static_cast<unsigned long>(hrBuf) << std::dec << "\n";
                                    needReopen = true;
                                }
                                break;
                            }
                            if (hrBuf == AUDCLNT_S_BUFFER_EMPTY) {
                                break;
                            }
                            if (frames == 0) {
                                audioOut.captureClient->ReleaseBuffer(0);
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
                            audioOut.captureClient->ReleaseBuffer(frames);

                            while (pcmAccum.size() >= chunkSamples) {
                                emitOpusFrame(pcmAccum.data());
                                lastEmit = std::chrono::steady_clock::now();
                                pcmAccum.erase(pcmAccum.begin(), pcmAccum.begin() + static_cast<ptrdiff_t>(chunkSamples));
                            }
                        }

                        if (needReopen) {
                            if (audioOut.client) {
                                audioOut.client->Stop();
                            }
                            audioOut.reset();
                            pcmAccum.clear();
                            if (WaitForSingleObject(stopEvent_, 250) == WAIT_OBJECT_0) {
                                break;
                            }
                            tryOpenCapture();
                            lastReopenTry = std::chrono::steady_clock::now();
                            if (stoppedDuringOpen) break;
                            lastEmit = std::chrono::steady_clock::now();
                            continue;
                        }

                        if (!audioOut.captureClient &&
                            (activeMode == "open_failed_silence" || activeMode == "app_include_failed_silence")) {
                            auto nowReopen = std::chrono::steady_clock::now();
                            if (std::chrono::duration_cast<std::chrono::milliseconds>(nowReopen - lastReopenTry).count() >= 1000) {
                                tryOpenCapture();
                                lastReopenTry = std::chrono::steady_clock::now();
                                if (stoppedDuringOpen) break;
                            }
                        }

                        if (!gotAny) {
                            auto now = std::chrono::steady_clock::now();
                            int burst = 0;
                            while (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEmit).count() >= 20 &&
                                   burst < 5 && running_.load()) {
                                if (!pcmAccum.empty()) {
                                    // Zero-pad trailing sub-20ms PCM cleanly instead of splicing stale audio later.
                                    pcmAccum.resize(chunkSamples, 0);
                                    emitOpusFrame(pcmAccum.data());
                                    pcmAccum.clear();
                                } else {
                                    emitOpusFrame(silenceFrame.data());
                                }
                                lastEmit += std::chrono::milliseconds(20);
                                ++burst;
                            }
                            if (now - lastEmit > std::chrono::milliseconds(100)) {
                                lastEmit = now;
                            }
                        }
                    }

                    if (audioOut.client) {
                        audioOut.client->Stop();
                    }
                }
            }

            if (paceTimer) {
                CloseHandle(paceTimer);
            }
            audioOut.reset();
            opus_encoder_destroy(encoder);
        }
    }

    if (mmcssHandle) {
        AvRevertMmThreadCharacteristics(mmcssHandle);
    }
    if (comInitialized) {
        CoUninitialize();
    }
}

} // namespace ts3sbcap
