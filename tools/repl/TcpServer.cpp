#include "TcpServer.h"

#include <algorithm>
#include <sstream>
#include <utility>
#include <vector>

#include <poll.h>

namespace ideath { namespace repl {

namespace {

struct Client
{
    int fd;
    std::string input;
};

/// Read what has arrived. Returns true once the client has finished sending.
///
/// Reading everything there is, not one chunk a round, keeps clients in order:
/// one that was done before the next connected runs first. The limit is there
/// for a client that never stops sending.
bool receive(Client& client)
{
    constexpr size_t kMaxPerRound = 1 << 20;
    char chunk[4096];
    for (size_t total = 0; total < kMaxPerRound;)
    {
        const ssize_t n = ::read(client.fd, chunk, sizeof(chunk));
        if (n <= 0)
            return n == 0 || !net::shouldRetry();
        client.input.append(chunk, static_cast<size_t>(n));
        total += static_cast<size_t>(n);
    }
    return false;
}

} // namespace

TcpServer::TcpServer(int port)
    : m_port(port)
{
}

TcpServer::~TcpServer()
{
    stop();
}

bool TcpServer::start(CommandHandler handler)
{
    stop();

    if (!m_wake.open("tcp"))
        return false;
    m_listenFd = net::listenLoopback(m_port, "tcp");
    if (m_listenFd < 0)
        return false;

    m_handler = std::move(handler);
    m_running = true;
    m_thread = std::thread(&TcpServer::run, this);
    return true;
}

void TcpServer::stop()
{
    if (!m_thread.joinable())
        return;

    m_running = false;
    m_wake.notify();
    m_thread.join();

    ::close(m_listenFd);
    m_listenFd = -1;
    m_wake.close();
}

void TcpServer::run()
{
    std::vector<Client> clients;
    std::vector<pollfd> polled;
    net::AcceptState accepting;

    while (m_running)
    {
        // poll() skips negative descriptors
        polled.clear();
        polled.push_back({ m_wake.fd(), POLLIN, 0 });
        polled.push_back({ accepting.pause ? -1 : m_listenFd, POLLIN, 0 });
        for (const Client& client : clients)
            polled.push_back({ client.fd, POLLIN, 0 });

        const int ready = ::poll(polled.data(), static_cast<nfds_t>(polled.size()),
                                 accepting.pause ? net::kAcceptRetryMs : -1);
        accepting.pause = false;
        if (ready < 0)
        {
            if (net::shouldRetry())
                continue;
            std::cerr << "[tcp] Failed to poll: " << std::strerror(errno) << std::endl;
            break;
        }

        for (size_t i = 0; i < clients.size() && m_running; ++i)
        {
            Client& client = clients[i];
            if (polled[i + 2].revents == 0 || !receive(client))
                continue;
            ::close(client.fd);
            client.fd = -1;
            runCommands(client.input);
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(),
                                     [](const Client& client) { return client.fd < 0; }),
                      clients.end());

        if (polled[1].revents != 0)
        {
            const int fd = net::acceptClient(m_listenFd, accepting, "tcp");
            if (fd >= 0)
                clients.push_back({ fd, {} });
        }
    }

    for (const Client& client : clients)
        if (client.fd >= 0)
            ::close(client.fd);
}

void TcpServer::runCommands(const std::string& text)
{
    std::istringstream stream(text);
    std::string line;
    while (m_running && std::getline(stream, line))
    {
        // Strip trailing \r
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            m_handler(line);
    }
}

}} // namespace ideath::repl
