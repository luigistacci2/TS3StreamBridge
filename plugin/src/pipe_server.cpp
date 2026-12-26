#include "pipe_server.h"
#include "json_util.h"

#include <bcrypt.h>
#include <sddl.h>
#include <vector>

namespace ts3sb {

std::string generateRandomHex(size_t numBytes) {
    std::vector<unsigned char> buf(numBytes);
    if (BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER ctr{};
        QueryPerformanceCounter(&ctr);
        DWORD pid = GetCurrentProcessId();
        for (size_t i = 0; i < numBytes; ++i) {
            buf[i] = static_cast<unsigned char>((ctr.QuadPart >> ((i % 8) * 8)) ^ (pid + i * 31));
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(numBytes * 2);
    for (unsigned char b : buf) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

static bool buildCurrentUserSecurityDescriptor(PSECURITY_DESCRIPTOR* outSd) {
    *outSd = nullptr;
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }
    DWORD size = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &size);
    if (size == 0) {
        CloseHandle(hToken);
        return false;
    }
    std::vector<unsigned char> buf(size);
    if (!GetTokenInformation(hToken, TokenUser, buf.data(), size, &size)) {
        CloseHandle(hToken);
        return false;
    }
    CloseHandle(hToken);

    auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sidStr)) {
        return false;
    }
    std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sidStr) + L")";
    LocalFree(sidStr);

    return ConvertStringSecurityDescriptorToSecurityDescriptorW(
        sddl.c_str(), SDDL_REVISION_1, outSd, nullptr) != FALSE;
}

// Safely cancels an in-flight overlapped I/O and waits for the kernel to finish touching OVERLAPPED/buffer.
static void cancelOverlappedAndWait(HANDLE pipe, OVERLAPPED& ov) {
    CancelIoEx(pipe, &ov);
    DWORD dummy = 0;
    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
}

PipeServer::PipeServer() = default;

PipeServer::~PipeServer() {
    try {
        stop(false);
    } catch (...) {
    }
}

bool PipeServer::start(MessageCallback onMessage, ConnectedCallback onConnected, DisconnectedCallback onDisconnected) {
    if (running_.load()) return true;

    onMessage_ = std::move(onMessage);
    onConnected_ = std::move(onConnected);
    onDisconnected_ = std::move(onDisconnected);

    DWORD pid = GetCurrentProcessId();
    pipeName_ = "\\\\.\\pipe\\ts3streambridge-ipc-" + std::to_string(pid) + "-" + generateRandomHex(8);
    token_ = generateRandomHex(32);

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    writeWakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!stopEvent_ || !writeWakeEvent_) {
        stop();
        return false;
    }

    running_.store(true);
    worker_ = std::thread([this]() { runLoop(); });
    return true;
}

void PipeServer::stop(bool processTerminating) {
    running_.store(false);
    authenticated_.store(false);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (worker_.joinable()) {
        // Never self-join (throws resource_deadlock_would_occur -> std::terminate in dtor)
        // and never wait on threads under the OS loader lock during abnormal process exit.
        if (processTerminating || worker_.get_id() == std::this_thread::get_id()) {
            worker_.detach();
        } else {
            worker_.join();
        }
    }
    if (processTerminating) {
        return;
    }
    std::lock_guard<std::mutex> lk(sendMu_);
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (writeWakeEvent_) {
        CloseHandle(writeWakeEvent_);
        writeWakeEvent_ = nullptr;
    }
    while (!sendQueue_.empty()) sendQueue_.pop();
}

void PipeServer::sendLine(const std::string& jsonLine) {
    std::lock_guard<std::mutex> lk(sendMu_);
    if (!running_.load() || !writeWakeEvent_) return;
    if (sendQueue_.size() >= 256) {
        sendQueue_.pop();
    }
    sendQueue_.push(jsonLine + "\n");
    SetEvent(writeWakeEvent_);
}

HANDLE PipeServer::createSecurePipeInstance() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!buildCurrentUserSecurityDescriptor(&sd) || !sd) {
        // Fail closed: never create an unrestricted named pipe.
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = sd;

    std::wstring wName = utf8ToWide(pipeName_);
    HANDLE pipe = CreateNamedPipeW(
        wName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        128 * 1024,
        128 * 1024,
        0,
        &sa
    );

    LocalFree(sd);
    return pipe;
}

bool PipeServer::waitOverlapped(HANDLE pipe, OVERLAPPED& ov, DWORD& bytesOut) {
    HANDLE handles[2] = { stopEvent_, ov.hEvent };
    DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (w == WAIT_OBJECT_0) {
        cancelOverlappedAndWait(pipe, ov);
        return false;
    }
    if (w == WAIT_OBJECT_0 + 1) {
        return GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) != FALSE;
    }
    cancelOverlappedAndWait(pipe, ov);
    return false;
}

bool PipeServer::flushPendingWrites(HANDLE pipe) {
    if (!authenticated_.load()) return true;
    for (;;) {
        std::string payload;
        {
            std::lock_guard<std::mutex> lk(sendMu_);
            if (sendQueue_.empty()) break;
            payload = std::move(sendQueue_.front());
            sendQueue_.pop();
        }

        const char* ptr = payload.data();
        size_t remaining = payload.size();
        while (remaining > 0 && running_.load()) {
            OVERLAPPED wov{};
            wov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!wov.hEvent) return false;

            DWORD written = 0;
            BOOL ok = WriteFile(pipe, ptr, static_cast<DWORD>(remaining), &written, &wov);
            if (!ok) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    ok = waitOverlapped(pipe, wov, written);
                }
            }
            CloseHandle(wov.hEvent);
            if (!ok || written == 0) {
                return false;
            }
            ptr += written;
            remaining -= written;
        }
    }
    return true;
}

void PipeServer::runLoop() {
    while (running_.load()) {
        HANDLE pipe = createSecurePipeInstance();
        if (pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(stopEvent_, 500) == WAIT_OBJECT_0) break;
            continue;
        }

        OVERLAPPED connOv{};
        connOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!connOv.hEvent) {
            CloseHandle(pipe);
            break;
        }

        BOOL connected = ConnectNamedPipe(pipe, &connOv);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                DWORD dummy = 0;
                connected = waitOverlapped(pipe, connOv, dummy);
            }
        }
        CloseHandle(connOv.hEvent);

        if (!connected || !running_.load()) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }

        // Purge any stale messages queued prior to this fresh backend connection.
        {
            std::lock_guard<std::mutex> lk(sendMu_);
            while (!sendQueue_.empty()) sendQueue_.pop();
        }

        authenticated_.store(false);
        std::string readBuffer;
        char chunk[4096];

        OVERLAPPED readOv{};
        readOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!readOv.hEvent) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }

        bool readPending = false;
        bool alive = true;

        while (running_.load() && alive) {
            if (!readPending) {
                ResetEvent(readOv.hEvent);
                DWORD immediate = 0;
                BOOL ok = ReadFile(pipe, chunk, sizeof(chunk), &immediate, &readOv);
                if (ok) {
                    if (immediate == 0) {
                        alive = false;
                        break;
                    }
                    readBuffer.append(chunk, immediate);
                } else {
                    DWORD err = GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        readPending = true;
                    } else {
                        alive = false;
                        break;
                    }
                }
            }

            if (readPending) {
                HANDLE handles[3] = { stopEvent_, readOv.hEvent, writeWakeEvent_ };
                DWORD w = WaitForMultipleObjects(3, handles, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    cancelOverlappedAndWait(pipe, readOv);
                    readPending = false;
                    alive = false;
                    break;
                } else if (w == WAIT_OBJECT_0 + 1) {
                    DWORD n = 0;
                    readPending = false;
                    if (!GetOverlappedResult(pipe, &readOv, &n, FALSE) || n == 0) {
                        alive = false;
                        break;
                    }
                    readBuffer.append(chunk, n);
                } else if (w == WAIT_OBJECT_0 + 2) {
                    if (!flushPendingWrites(pipe)) {
                        alive = false;
                        break;
                    }
                    continue;
                } else {
                    cancelOverlappedAndWait(pipe, readOv);
                    readPending = false;
                    alive = false;
                    break;
                }
            }

            if (readBuffer.size() > 1024 * 1024) {
                alive = false;
                break;
            }

            size_t nl = std::string::npos;
            while ((nl = readBuffer.find('\n')) != std::string::npos) {
                std::string line = readBuffer.substr(0, nl);
                readBuffer.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line.empty()) continue;

                if (!authenticated_.load()) {
                    std::string msgType;
                    std::string tok;
                    if (getJsonString(line, "type", msgType) && msgType == "auth" &&
                        getJsonString(line, "token", tok) && tok == token_) {
                        authenticated_.store(true);
                        if (onMessage_) onMessage_(line);
                        if (onConnected_) onConnected_();
                        if (!flushPendingWrites(pipe)) {
                            alive = false;
                            break;
                        }
                    } else {
                        alive = false;
                        break;
                    }
                } else {
                    if (onMessage_) onMessage_(line);
                }
            }

            if (alive && authenticated_.load()) {
                if (!flushPendingWrites(pipe)) {
                    alive = false;
                    break;
                }
            }
        }

        if (readPending) {
            cancelOverlappedAndWait(pipe, readOv);
        }
        CloseHandle(readOv.hEvent);

        bool wasAuthed = authenticated_.exchange(false);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);

        if (wasAuthed && onDisconnected_) {
            onDisconnected_();
        }
    }
}

} // namespace ts3sb
