#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

/// The POSIX socket pieces TcpServer and WsServer share. Each server is one
/// thread in poll() over non-blocking sockets, so no client can hold up
/// another one, or stop().
namespace ideath { namespace repl { namespace net {

/// How long a server leaves its listener alone after accept() failed, mostly for
/// want of file descriptors. Linux keeps the connection queued, so poll() would
/// return at once, over and over; macOS drops it.
constexpr int kAcceptRetryMs = 100;

inline bool setNonBlocking(int fd)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

/// The last call failed only because it would have to wait, or was interrupted.
inline bool shouldRetry()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

/// Listen on 127.0.0.1 only. Port 0 takes a free one; `port` returns the one in
/// use. Returns the non-blocking listener, or −1 after reporting the error.
inline int listenLoopback(int& port, const char* tag)
{
    const auto fail = [&](const char* what, int fd) {
        std::cerr << "[" << tag << "] Failed to " << what << " port " << port << ": "
                  << std::strerror(errno) << std::endl;
        if (fd >= 0)
            ::close(fd);
        return -1;
    };

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return fail("create a socket for", fd);

    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    socklen_t addrLen = sizeof(addr);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0)
        return fail("bind", fd);
    if (::listen(fd, 4) < 0 || !setNonBlocking(fd)
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &addrLen) < 0)
        return fail("listen on", fd);

    port = ntohs(addr.sin_port);
    return fd;
}

/// What a server remembers between calls of acceptClient().
struct AcceptState
{
    bool pause = false;    // leave the listener alone for kAcceptRetryMs
    bool reported = false; // the error has been printed, until accept() works again
};

/// Accept one waiting connection as a non-blocking socket, or return −1. A
/// failure is reported, since the client's commands may be lost with it.
inline int acceptClient(int listenFd, AcceptState& state, const char* tag)
{
    const int fd = ::accept(listenFd, nullptr, nullptr);
    if (fd < 0)
    {
        if (shouldRetry() || errno == ECONNABORTED)
            return -1;
        state.pause = true;
        if (!state.reported)
            std::cerr << "[" << tag << "] Failed to accept a client: "
                      << std::strerror(errno) << std::endl;
        state.reported = true;
        return -1;
    }
    state.reported = false;
    if (!setNonBlocking(fd))
    {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// Wakes a thread out of poll(). Closing a socket another thread waits on does
/// not do that everywhere (on Linux accept() keeps waiting), and the number of
/// a closed descriptor can be taken by a new one meanwhile.
class WakePipe
{
public:
    WakePipe() = default;
    ~WakePipe() { close(); }
    WakePipe(const WakePipe&) = delete;
    WakePipe& operator=(const WakePipe&) = delete;

    /// Returns false after reporting the error.
    bool open(const char* tag)
    {
        close();
        if (::pipe(fds_) == 0)
            return true;
        std::cerr << "[" << tag << "] Failed to create a pipe: "
                  << std::strerror(errno) << std::endl;
        fds_[0] = fds_[1] = -1;
        return false;
    }

    void close()
    {
        for (int& fd : fds_)
        {
            if (fd >= 0)
                ::close(fd);
            fd = -1;
        }
    }

    /// Readable from the first notify() on.
    int fd() const { return fds_[0]; }

    void notify()
    {
        const char byte = 0;
        while (::write(fds_[1], &byte, 1) < 0 && errno == EINTR) {}
    }

private:
    int fds_[2] = { -1, -1 };
};

/// What a non-blocking socket has not taken yet of the messages sent to it.
/// While something is pending, the caller sends nothing new: a message goes out
/// whole or not at all, and a slow reader costs one message of memory.
class SendBuffer
{
public:
    bool pending() const { return pos_ < data_.size(); }

    /// Send a message, keeping what the socket does not take now. Call only
    /// while nothing is pending. Returns false once the connection is gone.
    bool send(int fd, const std::string& message)
    {
        size_t sent = 0;
        if (!write(fd, message, sent))
            return false;
        data_.assign(message, sent, std::string::npos);
        pos_ = 0;
        return true;
    }

    /// Send more of what is pending. Returns false once the connection is gone.
    bool flush(int fd) { return write(fd, data_, pos_); }

private:
    static bool write(int fd, const std::string& data, size_t& pos)
    {
        while (pos < data.size())
        {
            // A peer that has gone must not raise SIGPIPE, which would end the
            // process.
            const ssize_t n = ::send(fd, data.data() + pos, data.size() - pos, MSG_NOSIGNAL);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                return shouldRetry();
            }
            pos += static_cast<size_t>(n);
        }
        return true;
    }

    std::string data_;
    size_t pos_ = 0;
};

}}} // namespace ideath::repl::net
