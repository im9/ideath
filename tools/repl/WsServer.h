#pragma once

#include "LoopbackSocket.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

namespace ideath { namespace repl {

/// Lightweight WebSocket server for streaming audio data to a browser viewer.
/// Minimal RFC 6455 implementation — binary frames only, no extensions.
/// Audio thread pushes samples into a ring buffer; the server thread drains the
/// buffer and broadcasts to connected clients. A viewer that reads too slowly
/// misses frames, always whole ones, and holds up nobody else.
class WsServer
{
public:
    /// Port 0 listens on a free port, see port().
    explicit WsServer(int port = 7778);
    ~WsServer();

    /// Listen, and serve viewers in a background thread. Returns false (after
    /// reporting why) if the port cannot be opened.
    bool start();

    /// Stop the thread and close connections. Never waits for a client.
    void stop();

    /// The port in use once start() has returned true.
    int port() const { return port_; }

    /// Push one sample from the audio thread (lock-free ring buffer).
    void pushSample(float sample);

    /// Set the sample rate (for metadata in the stream).
    void setSampleRate(float sr) { sampleRate_.store(sr, std::memory_order_relaxed); }

    /// Number of connected viewers (handshake done).
    int clientCount() const { return clientCount_.load(std::memory_order_relaxed); }

private:
    struct Client
    {
        int fd;
        std::string request; // HTTP request so far, until the handshake
        bool viewing = false; // handshake done
        net::SendBuffer out{};
    };

    void run();
    static bool receive(Client& client);
    std::string nextFrame();

    int port_;
    int listenFd_ = -1;
    net::WakePipe wake_;
    std::atomic<bool> running_{false};
    std::atomic<float> sampleRate_{44100.0f};
    std::atomic<int> clientCount_{0};
    std::thread thread_;

    // Lock-free ring buffer for audio samples (audio thread → server thread).
    // The samples are atomic because the audio thread never waits: it may write
    // over one that is being read.
    static constexpr size_t kRingCapacity = 8192;
    std::atomic<float> ring_[kRingCapacity]{};
    std::atomic<size_t> ringWrite_{0};
    size_t ringRead_ = 0; // only accessed by the server thread
};

}} // namespace ideath::repl
