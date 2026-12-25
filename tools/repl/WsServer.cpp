#include "WsServer.h"

#include "Sha1.h"

#include <algorithm>
#include <chrono>
#include <cstdint>

#include <netinet/tcp.h>
#include <poll.h>

namespace ideath { namespace repl {

// --- Base64 encode ---
static std::string base64Encode(const uint8_t* data, size_t len)
{
    static const char* table =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((len + 2) / 3 * 4);

    for (size_t i = 0; i < len; i += 3)
    {
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);

        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += (i + 1 < len) ? table[(n >> 6) & 0x3F] : '=';
        out += (i + 2 < len) ? table[n & 0x3F] : '=';
    }
    return out;
}

/// A page opened from a file or served by this machine. The host has to match as
/// a whole: localhost.example.com is somebody else's.
static bool isLocalOrigin(const std::string& origin)
{
    if (origin == "null" // file:// origin in some browsers
        || origin.find("file://") == 0)
        return true;

    for (const std::string local : { "http://localhost", "http://127.0.0.1",
                                     "https://localhost", "https://127.0.0.1" })
        if (origin == local || origin.find(local + ":") == 0) // any port
            return true;
    return false;
}

/// The reply that accepts a viewer's opening handshake, or an empty string to
/// refuse the request.
static std::string handshakeReply(const std::string& request)
{
    // Reject non-WebSocket requests (must be GET with Upgrade header)
    if (request.find("Upgrade: websocket") == std::string::npos
        && request.find("Upgrade: WebSocket") == std::string::npos)
        return {};

    // Origin check: only allow local origins (file://, localhost, 127.0.0.1)
    auto originPos = request.find("Origin: ");
    if (originPos != std::string::npos)
    {
        auto originEnd = request.find("\r\n", originPos);
        std::string origin = request.substr(originPos + 8, originEnd - originPos - 8);
        if (!isLocalOrigin(origin))
        {
            std::cerr << "[ws] Rejected connection from origin: " << origin << std::endl;
            return {};
        }
    }

    // Find Sec-WebSocket-Key header
    std::string keyHeader = "Sec-WebSocket-Key: ";
    auto pos = request.find(keyHeader);
    if (pos == std::string::npos)
        return {};

    auto keyStart = pos + keyHeader.size();
    auto keyEnd = request.find("\r\n", keyStart);
    if (keyEnd == std::string::npos)
        return {};

    std::string key = request.substr(keyStart, keyEnd - keyStart);

    // Compute accept hash: SHA1(key + magic) → base64
    const auto hash = sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");

    return "HTTP/1.1 101 Switching Protocols\r\n"
           "Upgrade: websocket\r\n"
           "Connection: Upgrade\r\n"
           "Sec-WebSocket-Accept: " + base64Encode(hash.data(), hash.size()) + "\r\n"
           "\r\n";
}

static std::string binaryFrame(const std::string& payload)
{
    const size_t len = payload.size();

    // WebSocket binary frame: opcode 0x82
    uint8_t header[10];
    size_t headerLen = 0;

    header[0] = 0x82; // FIN + binary opcode
    headerLen = 1;

    if (len < 126)
    {
        header[1] = static_cast<uint8_t>(len);
        headerLen = 2;
    }
    else if (len < 65536)
    {
        header[1] = 126;
        header[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        header[3] = static_cast<uint8_t>(len & 0xFF);
        headerLen = 4;
    }
    else
    {
        header[1] = 127;
        for (int i = 0; i < 8; ++i)
            header[2 + i] = static_cast<uint8_t>((len >> (56 - 8 * i)) & 0xFF);
        headerLen = 10;
    }

    return std::string(reinterpret_cast<const char*>(header), headerLen) + payload;
}

WsServer::WsServer(int port)
    : port_(port)
{
}

WsServer::~WsServer()
{
    stop();
}

bool WsServer::start()
{
    stop();

    if (!wake_.open("ws"))
        return false;
    listenFd_ = net::listenLoopback(port_, "ws");
    if (listenFd_ < 0)
        return false;

    running_ = true;
    thread_ = std::thread(&WsServer::run, this);
    return true;
}

void WsServer::stop()
{
    if (!thread_.joinable())
        return;

    running_ = false;
    wake_.notify();
    thread_.join();

    ::close(listenFd_);
    listenFd_ = -1;
    wake_.close();
}

void WsServer::pushSample(float sample)
{
    size_t wp = ringWrite_.load(std::memory_order_relaxed);
    ring_[wp % kRingCapacity].store(sample, std::memory_order_relaxed);
    ringWrite_.store(wp + 1, std::memory_order_release);
}

void WsServer::run()
{
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::milliseconds kSendInterval{ 20 };

    std::vector<Client> clients;
    std::vector<pollfd> polled;
    net::AcceptState accepting;
    Clock::time_point nextSend = Clock::now();

    const auto drop = [](Client& client) {
        ::close(client.fd);
        client.fd = -1;
    };

    while (running_)
    {
        // Wake up for the next frame only if somebody is watching
        int timeoutMs = accepting.pause ? net::kAcceptRetryMs : -1;
        if (clientCount() > 0)
        {
            const auto wait = std::chrono::ceil<std::chrono::milliseconds>(nextSend - Clock::now());
            timeoutMs = static_cast<int>(std::clamp(wait, decltype(wait)::zero(), kSendInterval).count());
        }

        // poll() skips negative descriptors
        polled.clear();
        polled.push_back({ wake_.fd(), POLLIN, 0 });
        polled.push_back({ accepting.pause ? -1 : listenFd_, POLLIN, 0 });
        for (const Client& client : clients)
        {
            const int events = client.out.pending() ? POLLIN | POLLOUT : POLLIN;
            polled.push_back({ client.fd, static_cast<short>(events), 0 });
        }

        const int ready = ::poll(polled.data(), static_cast<nfds_t>(polled.size()), timeoutMs);
        accepting.pause = false;
        if (ready < 0)
        {
            if (net::shouldRetry())
                continue;
            std::cerr << "[ws] Failed to poll: " << std::strerror(errno) << std::endl;
            break;
        }

        for (size_t i = 0; i < clients.size(); ++i)
        {
            Client& client = clients[i];
            const int events = polled[i + 2].revents;
            if (((events & ~POLLOUT) != 0 && !receive(client))
                || ((events & POLLOUT) != 0 && !client.out.flush(client.fd)))
                drop(client);
        }

        if (clientCount() > 0 && Clock::now() >= nextSend)
        {
            nextSend = Clock::now() + kSendInterval;
            const std::string frame = nextFrame();
            if (!frame.empty())
            {
                for (Client& client : clients)
                    if (client.fd >= 0 && client.viewing && !client.out.pending()
                        && !client.out.send(client.fd, frame))
                        drop(client);
            }
        }

        clients.erase(std::remove_if(clients.begin(), clients.end(),
                                     [](const Client& client) { return client.fd < 0; }),
                      clients.end());
        clientCount_ = static_cast<int>(std::count_if(clients.begin(), clients.end(),
                                                      [](const Client& client) { return client.viewing; }));

        if (polled[1].revents != 0)
        {
            const int fd = net::acceptClient(listenFd_, accepting, "ws");
            if (fd >= 0)
            {
                // Disable Nagle for low latency
                int flag = 1;
                ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
                clients.push_back({ fd, {} });
            }
        }
    }

    for (const Client& client : clients)
        ::close(client.fd);
    clientCount_ = 0;
}

/// Read what a client sent: its handshake, answered once it is complete, then
/// anything a viewer says, which is ignored. Returns false when the connection
/// is to be closed.
bool WsServer::receive(Client& client)
{
    // Servers commonly allow 8 KiB of request headers
    constexpr size_t kMaxRequest = 8192;

    char chunk[2048];
    const ssize_t n = ::read(client.fd, chunk, sizeof(chunk));
    if (n <= 0)
        return n < 0 && net::shouldRetry();
    if (client.viewing)
        return true;

    client.request.append(chunk, static_cast<size_t>(n));
    if (client.request.find("\r\n\r\n") == std::string::npos)
        return client.request.size() < kMaxRequest;

    const std::string reply = handshakeReply(client.request);
    client.request.clear();
    client.viewing = true;
    return !reply.empty() && client.out.send(client.fd, reply);
}

/// The samples since the last call as a WebSocket frame, empty if there are
/// none. Payload:
///   4 bytes: float32 sampleRate (little-endian)
///   N * 4 bytes: float32 samples (little-endian)
std::string WsServer::nextFrame()
{
    constexpr size_t kBatchSize = 1024; // samples per frame (~23ms at 44100)

    // Behind by more than a batch: skip old samples, send the most recent
    const size_t wp = ringWrite_.load(std::memory_order_acquire);
    const size_t count = std::min(wp - ringRead_, kBatchSize);
    ringRead_ = wp;
    if (count == 0)
        return {};

    std::string payload(4 + count * 4, '\0');
    const float sr = sampleRate_.load(std::memory_order_relaxed);
    std::memcpy(&payload[0], &sr, 4);
    for (size_t i = 0; i < count; ++i)
    {
        const float s = ring_[(wp - count + i) % kRingCapacity].load(std::memory_order_relaxed);
        std::memcpy(&payload[4 + i * 4], &s, 4);
    }
    return binaryFrame(payload);
}

}} // namespace ideath::repl
