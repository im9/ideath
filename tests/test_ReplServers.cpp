#include <catch2/catch_test_macros.hpp>
#include <LoopbackSocket.h>
#include <Sha1.h>
#include <TcpServer.h>
#include <WsServer.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/time.h>

using ideath::repl::TcpServer;
using ideath::repl::WsServer;
namespace net = ideath::repl::net;

// Every server listens on a free port of its own, so the tests can run beside a
// REPL and beside each other.

namespace {

// How long to wait for something that has to happen. It only turns a hang into
// a failure: nothing here asserts how fast anything is, so it is far above any
// scheduling delay of a loaded machine.
constexpr std::chrono::seconds kHangGuard{ 20 };

class Connection
{
public:
    explicit Connection(int port)
        : fd_(::socket(AF_INET, SOCK_STREAM, 0))
    {
        REQUIRE(fd_ >= 0);
        const timeval guard{ static_cast<time_t>(kHangGuard.count()), 0 };
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &guard, sizeof(guard));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(static_cast<uint16_t>(port));
        REQUIRE(::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    }
    ~Connection() { close(); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void send(const std::string& text)
    {
        REQUIRE(::send(fd_, text.data(), text.size(), MSG_NOSIGNAL)
                == static_cast<ssize_t>(text.size()));
    }

    // Exactly `size` bytes, fewer if the connection ends or the guard runs out.
    std::string read(size_t size)
    {
        std::string data(size, '\0');
        size_t got = 0;
        while (got < size)
        {
            const ssize_t n = ::recv(fd_, &data[got], size - got, 0);
            if (n <= 0)
                break;
            got += static_cast<size_t>(n);
        }
        data.resize(got);
        return data;
    }

    std::string readHeaders()
    {
        std::string text;
        while (text.find("\r\n\r\n") == std::string::npos)
        {
            const std::string c = read(1);
            if (c.empty())
                break;
            text += c;
        }
        return text;
    }

    // The server closed the connection (not: the guard ran out).
    bool closedByServer()
    {
        char byte;
        const ssize_t n = ::recv(fd_, &byte, 1, 0);
        return n == 0 || (n < 0 && errno == ECONNRESET);
    }

    void close()
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
    }

private:
    int fd_;
};

// The command lines a server has run.
class Lines
{
public:
    void add(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(line);
        changed_.notify_all();
    }

    std::vector<std::string> waitFor(size_t count)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait_for(lock, kHangGuard, [&] { return lines_.size() >= count; });
        return lines_;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<std::string> lines_;
};

// stop() returns while `client` is connected. If it does not, closing the client
// lets the test end with a failure instead of hanging.
template <typename Server>
bool stopsWithClient(Server& server, Connection& client)
{
    auto stopped = std::async(std::launch::async, [&] { server.stop(); });
    const bool ok = stopped.wait_for(kHangGuard) == std::future_status::ready;
    client.close();
    return ok;
}

using Batch = std::vector<std::string>;

// The key and the accept value of the example in RFC 6455 §1.3.
const std::string kRequest =
    "GET / HTTP/1.1\r\n"
    "Host: 127.0.0.1\r\n"
    "Upgrade: websocket\r\n"
    "Connection: Upgrade\r\n"
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
    "Sec-WebSocket-Version: 13\r\n";
const std::string kAccept = "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n";

void openViewer(Connection& viewer)
{
    viewer.send(kRequest + "\r\n");
    const std::string reply = viewer.readHeaders();
    REQUIRE(reply.find("HTTP/1.1 101 ") == 0);
    REQUIRE(reply.find(kAccept) != std::string::npos);
}

// The floats of one binary frame; empty if what comes is not one.
std::vector<float> readFrame(Connection& viewer)
{
    const auto byte = [](const std::string& s, size_t i) { return static_cast<uint8_t>(s[i]); };

    const std::string head = viewer.read(2);
    if (head.size() != 2 || byte(head, 0) != 0x82)
        return {};
    size_t size = byte(head, 1);
    if (size == 126)
    {
        const std::string ext = viewer.read(2);
        if (ext.size() != 2)
            return {};
        size = static_cast<size_t>(byte(ext, 0) << 8 | byte(ext, 1));
    }
    const std::string payload = viewer.read(size);
    if (payload.size() != size || size % 4 != 0)
        return {};
    std::vector<float> values(size / 4);
    std::memcpy(values.data(), payload.data(), size);
    return values;
}

// Pushes a ramp of whole numbers, as the audio thread pushes samples, until it
// goes out of scope.
class SampleSource
{
public:
    explicit SampleSource(WsServer& server)
        : thread_([this, &server] {
              // Below 2^24 every whole number is exact in float
              uint32_t n = 0;
              while (running_)
              {
                  for (int i = 0; i < 64; ++i)
                      server.pushSample(static_cast<float>(n++ & 0xFFFFFF));
                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
              }
          })
    {
    }
    ~SampleSource()
    {
        running_ = false;
        thread_.join();
    }

private:
    std::atomic<bool> running_{ true };
    std::thread thread_;
};

std::string hex(const std::string& message)
{
    std::string text;
    for (const uint8_t byte : ideath::repl::sha1(message))
    {
        text += "0123456789abcdef"[byte >> 4];
        text += "0123456789abcdef"[byte & 15];
    }
    return text;
}

} // namespace

TEST_CASE("REPL TCP server runs a client's lines in order", "[repl][tcp]")
{
    Lines lines;
    TcpServer server(0);
    REQUIRE(server.start([&](const std::string& line) { lines.add(line); }));

    Connection client(server.port());
    client.send("osc saw 440\r\n\n\r\nvol 0.5\nstop"); // CRLF, blank lines, no last newline
    client.close();

    REQUIRE(lines.waitFor(3) == Batch{ "osc saw 440", "vol 0.5", "stop" });
}

TEST_CASE("REPL TCP server serves other clients while one is idle", "[repl][tcp]")
{
    Lines lines;
    TcpServer server(0);
    REQUIRE(server.start([&](const std::string& line) { lines.add(line); }));

    Connection silent(server.port());
    Connection halfway(server.port());
    halfway.send("track 2\npreset ");

    for (const char* text : { "a1\na2\n", "b1\nb2\n" })
    {
        Connection client(server.port());
        client.send(text);
    }
    REQUIRE(lines.waitFor(4) == Batch{ "a1", "a2", "b1", "b2" });

    // The slow client's lines run together, once it is done
    halfway.send("acid\n");
    halfway.close();
    REQUIRE(lines.waitFor(6) == Batch{ "a1", "a2", "b1", "b2", "track 2", "preset acid" });
}

TEST_CASE("REPL TCP server keeps a long batch ahead of the client after it", "[repl][tcp]")
{
    // The first client is done before the second connects, but its text takes
    // several reads (4 KiB each): 2000 lines × 7 bytes = 14 kB.
    std::string text;
    Batch expected;
    for (int i = 1000; i < 3000; ++i)
    {
        expected.push_back("l " + std::to_string(i));
        text += expected.back() + "\n";
    }
    expected.push_back("last");

    Lines lines;
    TcpServer server(0);
    REQUIRE(server.start([&](const std::string& line) { lines.add(line); }));

    Connection first(server.port());
    first.send(text);
    first.close();
    Connection second(server.port());
    second.send("last\n");
    second.close();

    REQUIRE(lines.waitFor(expected.size()) == expected);
}

TEST_CASE("REPL TCP server stops with clients connected", "[repl][tcp]")
{
    Lines lines;
    TcpServer server(0);
    REQUIRE(server.start([&](const std::string& line) { lines.add(line); }));

    Connection idle(server.port());
    idle.send("not finished");
    // Once this one has been served, the idle one has been accepted too
    Connection other(server.port());
    other.send("x\n");
    other.close();
    REQUIRE(lines.waitFor(1) == Batch{ "x" });

    REQUIRE(stopsWithClient(server, idle));
    REQUIRE(lines.waitFor(1) == Batch{ "x" });
}

TEST_CASE("REPL TCP server's stop waits for the running command", "[repl][tcp]")
{
    std::promise<void> entered;
    std::promise<void> release;
    std::atomic<bool> finished{ false };
    TcpServer server(0);
    REQUIRE(server.start([&](const std::string&) {
        entered.set_value();
        release.get_future().wait();
        finished = true;
    }));

    Connection client(server.port());
    client.send("one\n");
    client.close();
    REQUIRE(entered.get_future().wait_for(kHangGuard) == std::future_status::ready);

    // The handler may use what its owner destroys after stop()
    auto finishedAtStop = std::async(std::launch::async, [&] {
        server.stop();
        return finished.load();
    });
    // A stop() that waits cannot return yet, however long this takes. The 100 ms
    // are for one that does not wait to show itself.
    const bool waited = finishedAtStop.wait_for(std::chrono::milliseconds(100))
                        == std::future_status::timeout;
    release.set_value();
    REQUIRE(finishedAtStop.get());
    REQUIRE(waited);
}

TEST_CASE("REPL servers report a port in use, and start again after stop", "[repl][tcp][ws]")
{
    Lines lines;
    const auto handler = [&](const std::string& line) { lines.add(line); };
    TcpServer tcp(0);
    REQUIRE(tcp.start(handler));

    TcpServer tcpTaken(tcp.port());
    REQUIRE_FALSE(tcpTaken.start(handler));
    WsServer wsTaken(tcp.port());
    REQUIRE_FALSE(wsTaken.start());

    tcp.stop();
    tcp.stop(); // again: nothing to do
    REQUIRE(tcp.start(handler));
    Connection client(tcp.port());
    client.send("again\n");
    client.close();
    REQUIRE(lines.waitFor(1) == Batch{ "again" });
}

TEST_CASE("REPL SHA-1 matches the published vectors", "[repl][ws]")
{
    // FIPS 180 examples: one block, two blocks, a million letters
    REQUIRE(hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    REQUIRE(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
            == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    REQUIRE(hex(std::string(1000000, 'a')) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    REQUIRE(hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
}

TEST_CASE("REPL viewer server streams the samples in whole frames", "[repl][ws]")
{
    WsServer server(0);
    server.setSampleRate(48000.0f);
    REQUIRE(server.start());
    SampleSource source(server);

    Connection viewer(server.port());
    openViewer(viewer);

    // 20 frames at one per 20 ms are 0.4 s of 64 samples per ms or less, enough
    // to go round the 8192-sample ring
    for (int frame = 0; frame < 20; ++frame)
    {
        const std::vector<float> values = readFrame(viewer);
        // Sample rate, then 1 to 1024 samples of the ramp
        REQUIRE(values.size() >= 2);
        REQUIRE(values.size() <= 1025);
        REQUIRE(values[0] == 48000.0f);
        size_t wrong = 0;
        for (size_t i = 2; i < values.size(); ++i)
            wrong += (static_cast<int>(values[i]) - static_cast<int>(values[i - 1]) - 1) % 8192 != 0;
        // Consecutive samples are one apart. If the server thread is held up while
        // it reads, the source may lap it, which puts a sample from a whole number
        // of rings (8192) later in the same place; the ramp's wrap at 2^24 is a
        // whole number of rings too.
        REQUIRE(wrong == 0);
    }
    REQUIRE(server.clientCount() == 1);
}

TEST_CASE("REPL viewer server serves viewers while a handshake is unfinished", "[repl][ws]")
{
    WsServer server(0);
    REQUIRE(server.start());
    SampleSource source(server);

    Connection silent(server.port());
    Connection halfway(server.port());
    halfway.send(kRequest); // the blank line that ends it is missing

    Connection viewer(server.port());
    openViewer(viewer);
    REQUIRE_FALSE(readFrame(viewer).empty());

    halfway.send("\r\n");
    REQUIRE(halfway.readHeaders().find(kAccept) != std::string::npos);
    REQUIRE_FALSE(readFrame(halfway).empty());

    REQUIRE(stopsWithClient(server, silent));
    REQUIRE(server.clientCount() == 0);
}

TEST_CASE("REPL viewer server refuses what is not a local viewer", "[repl][ws]")
{
    WsServer server(0);
    REQUIRE(server.start());

    Connection plain(server.port());
    plain.send("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    REQUIRE(plain.closedByServer());

    // Headers that have not ended by the 8 KiB limit
    Connection endless(server.port());
    endless.send(std::string(8192, 'x'));
    REQUIRE(endless.closedByServer());
}

TEST_CASE("REPL viewer server accepts local origins only", "[repl][ws]")
{
    WsServer server(0);
    REQUIRE(server.start());

    // "null" is what browsers send for a page opened from a file
    for (const char* origin : { "null", "file://", "http://localhost", "http://localhost:8080",
                                "https://localhost:8443", "http://127.0.0.1", "https://127.0.0.1:3000" })
    {
        INFO(origin);
        Connection viewer(server.port());
        viewer.send(kRequest + "Origin: " + origin + "\r\n\r\n");
        REQUIRE(viewer.readHeaders().find(kAccept) != std::string::npos);
    }

    // Among them, foreign hosts whose names begin like a local one
    for (const char* origin : { "https://example.com", "http://localhost.example.com",
                                "https://localhost.example.com:8080", "http://127.0.0.1.example.com",
                                "http://localhostile.example", "http://127.0.0.10", "nullable" })
    {
        INFO(origin);
        Connection viewer(server.port());
        viewer.send(kRequest + "Origin: " + origin + "\r\n\r\n");
        REQUIRE(viewer.closedByServer());
    }
}

TEST_CASE("REPL send buffer keeps messages whole on a slow connection", "[repl][ws]")
{
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    REQUIRE(net::setNonBlocking(fds[0]));
    REQUIRE(net::setNonBlocking(fds[1]));

    // More than the socket holds (the default buffers are 8 KiB on macOS and
    // 208 KiB on Linux), so an empty socket takes the start of a message and not
    // the rest
    constexpr size_t kMessage = 1 << 20;
    std::string sent, received;
    net::SendBuffer buffer;

    const auto readSome = [&] {
        std::string chunk(65536, '\0');
        const ssize_t n = ::read(fds[1], &chunk[0], chunk.size());
        if (n > 0)
            received.append(chunk, 0, static_cast<size_t>(n));
        return n > 0;
    };

    for (const char letter : { 'a', 'b', 'c' })
    {
        const std::string message(kMessage, letter);
        sent += message;
        REQUIRE(buffer.send(fds[0], message));
        REQUIRE(buffer.pending());
        while (received.size() < sent.size())
        {
            REQUIRE(readSome()); // so part of it did go out
            REQUIRE(buffer.flush(fds[0]));
        }
        REQUIRE_FALSE(buffer.pending());
    }
    REQUIRE(received == sent);

    // The other side is gone: reported, without a SIGPIPE that would end the test
    ::close(fds[1]);
    REQUIRE_FALSE(buffer.send(fds[0], "x"));
    ::close(fds[0]);
}

TEST_CASE("REPL viewer server drops a viewer that leaves", "[repl][ws]")
{
    WsServer server(0);
    REQUIRE(server.start());
    const auto waitForCount = [&](int count) {
        const auto deadline = std::chrono::steady_clock::now() + kHangGuard;
        while (server.clientCount() != count && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return server.clientCount() == count;
    };

    {
        Connection viewer(server.port());
        openViewer(viewer);
        REQUIRE(waitForCount(1));
    }

    // No sample has been pushed, so it is the closed connection that is noticed,
    // not a failing send
    REQUIRE(waitForCount(0));

    Connection next(server.port());
    openViewer(next);
    SampleSource source(server);
    REQUIRE_FALSE(readFrame(next).empty()); // sent only once it is counted
    REQUIRE(server.clientCount() == 1);
}
