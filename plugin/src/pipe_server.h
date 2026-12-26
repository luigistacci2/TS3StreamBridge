#pragma once

#include <Windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

namespace ts3sb {

// Authenticated Windows Named Pipe server (NDJSON) restricted to the current user SID.
class PipeServer {
public:
    using MessageCallback = std::function<void(const std::string& jsonLine)>;
    using ConnectedCallback = std::function<void()>;
    using DisconnectedCallback = std::function<void()>;

    PipeServer();
    ~PipeServer();

    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // Starts the named pipe server thread. Generates unique pipe name and 256-bit hex token.
    bool start(MessageCallback onMessage, ConnectedCallback onConnected, DisconnectedCallback onDisconnected);

    // Stops the server cleanly without blocking indefinitely.
    void stop(bool processTerminating = false);

    // Queues a single-line JSON message (without trailing newline; '\n' is appended).
    void sendLine(const std::string& jsonLine);

    const std::string& pipeName() const { return pipeName_; }
    const std::string& sessionToken() const { return token_; }
    bool isAuthenticated() const { return authenticated_.load(); }

private:
    void runLoop();
    HANDLE createSecurePipeInstance();
    bool waitOverlapped(HANDLE pipe, OVERLAPPED& ov, DWORD& bytesOut);
    bool flushPendingWrites(HANDLE pipe);

    std::string pipeName_;
    std::string token_;

    MessageCallback onMessage_;
    ConnectedCallback onConnected_;
    DisconnectedCallback onDisconnected_;

    HANDLE stopEvent_ = nullptr;
    HANDLE writeWakeEvent_ = nullptr;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> authenticated_{false};

    std::mutex sendMu_;
    std::queue<std::string> sendQueue_;
};

std::string generateRandomHex(size_t numBytes);
std::wstring utf8ToWide(const std::string& utf8);
std::string wideToUtf8(const std::wstring& wide);

} // namespace ts3sb
