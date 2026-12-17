#include "httpserver.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace gss
{
    namespace
    {
        bool send_all(int fd, const char *data, size_t size)
        {
            while (size > 0)
            {
                const ssize_t n = ::send(fd, data, size, 0);
                if (n <= 0) { return false; }
                data += n; size -= static_cast<size_t>(n);
            }
            return true;
        }

        std::string lower(std::string s) { std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); }); return s; }
    } // namespace

    bool FakeDriveServer::start()
    {
        m_listen = ::socket(AF_INET, SOCK_STREAM, 0);
        if (m_listen < 0) { return false; }
        int yes = 1;
        setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port        = 0;
        if (::bind(m_listen, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || ::listen(m_listen, 16) != 0) { return false; }
        socklen_t len = sizeof(addr);
        getsockname(m_listen, reinterpret_cast<sockaddr *>(&addr), &len);
        m_port = ntohs(addr.sin_port);
        m_stop = false;
        m_thread = std::thread([this] { run(); });
        return true;
    }

    void FakeDriveServer::stop()
    {
        if (m_listen < 0) { return; }
        m_stop = true;
        ::shutdown(m_listen, SHUT_RDWR);
        ::close(m_listen);
        m_listen = -1;
        if (m_thread.joinable()) { m_thread.join(); }
    }

    void FakeDriveServer::run()
    {
        while (!m_stop)
        {
            pollfd p{m_listen, POLLIN, 0};
            if (::poll(&p, 1, 100) <= 0) { continue; }
            const int client = ::accept(m_listen, nullptr, nullptr);
            if (client < 0) { continue; }
            handle(client);
            ::close(client);
        }
    }

    void FakeDriveServer::handle(int client)
    {
        std::string buffer;
        size_t headEnd = std::string::npos;
        char chunk[16384];
        while (headEnd == std::string::npos)
        {
            const ssize_t n = ::recv(client, chunk, sizeof(chunk), 0);
            if (n <= 0) { return; }
            buffer.append(chunk, static_cast<size_t>(n));
            headEnd = buffer.find("\r\n\r\n");
        }
        HttpRequest request;
        const size_t lineEnd = buffer.find("\r\n");
        const std::string line = buffer.substr(0, lineEnd);
        const size_t sp1 = line.find(' '), sp2 = line.find(' ', sp1 + 1);
        request.method = line.substr(0, sp1);
        std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t contentLength = 0;
        std::string host;
        size_t pos = lineEnd + 2;
        while (pos < headEnd)
        {
            const size_t eol = buffer.find("\r\n", pos);
            const std::string header = buffer.substr(pos, eol - pos);
            const size_t colon = header.find(':');
            if (colon != std::string::npos)
            {
                std::string name = header.substr(0, colon), value = header.substr(colon + 1);
                value.erase(0, value.find_first_not_of(' '));
                if (lower(name) == "host") { host = value; }
                if (lower(name) == "content-length") { contentLength = static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10)); }
                request.headers.push_back({name, value});
            }
            pos = eol + 2;
        }
        request.body = buffer.substr(headEnd + 4);
        while (request.body.size() < contentLength)
        {
            const ssize_t n = ::recv(client, chunk, sizeof(chunk), 0);
            if (n <= 0) { return; }
            request.body.append(chunk, static_cast<size_t>(n));
        }
        ++requests;

        if (drop_next > 0) { --drop_next; return; }
        if (stall_ms > 0) { usleep(static_cast<useconds_t>(stall_ms) * 1000); }

        // Put back the Google host the core asked for (the curl hook turned it into /www/... or /oauth2/...).
        if (host == "www.googleapis.com")          { target = "https://www.googleapis.com" + target; }
        else if (host == "oauth2.googleapis.com")  { target = "https://oauth2.googleapis.com" + target; }
        else if (target.compare(0, 4, "/www") == 0)         { target = "https://www.googleapis.com" + target.substr(4); }
        else if (target.compare(0, 7, "/oauth2") == 0) { target = "https://oauth2.googleapis.com" + target.substr(7); }
        request.url = target;

        HttpResponse response;
        { std::lock_guard<std::mutex> guard(lock); response = drive.perform(request); }

        if (truncate_next > 0)
        {
            --truncate_next;
            const std::string head = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(response.body.size() + 5000) + "\r\nConnection: close\r\n\r\n";
            send_all(client, head.data(), head.size());
            send_all(client, response.body.data(), response.body.size() / 2);
            return;
        }
        std::string extra;
        for (const auto &[name, value] : response.headers) { extra += name + ": " + value + "\r\n"; }
        const std::string head = "HTTP/1.1 " + std::to_string(response.status) + " X\r\nContent-Type: application/json\r\n" + extra + "Content-Length: " +
                                 std::to_string(response.body.size()) + "\r\nConnection: close\r\n\r\n";
        send_all(client, head.data(), head.size());
        send_all(client, response.body.data(), response.body.size());
    }
} // namespace gss
