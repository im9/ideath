#pragma once

#include "LoopbackSocket.h"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace ideath { namespace repl {

/// Lightweight TCP server that accepts connections and feeds lines
/// to a command handler. Designed for editor integration (Cmd+Enter workflow).
///
/// A client's lines run once it has finished sending (closed its side), as one
/// batch that no other client's lines get into. Any number of clients can stay
/// connected meanwhile.
class TcpServer
{
public:
    using CommandHandler = std::function<void(const std::string&)>;

    /// Port 0 listens on a free port, see port().
    explicit TcpServer(int port = 7777);
    ~TcpServer();

    /// Listen, and serve clients in a background thread, which is the one that
    /// calls the handler. Returns false (after reporting why) if the port
    /// cannot be opened.
    bool start(CommandHandler handler);

    /// Stop the server and join the thread. Waits for a command that is running,
    /// never for a client; lines that have not run yet are dropped.
    void stop();

    /// The port in use once start() has returned true.
    int port() const { return m_port; }

private:
    void run();
    void runCommands(const std::string& text);

    int m_port;
    int m_listenFd = -1;
    net::WakePipe m_wake;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    CommandHandler m_handler;
};

}} // namespace ideath::repl
