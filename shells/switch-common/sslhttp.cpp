#include "sslhttp.hpp"

#include "httpwire.hpp"
#include "log.hpp"

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace gssnx
{
    namespace
    {
        constexpr size_t MAX_BODY = 32u * 1024u * 1024u;

        std::string lower(std::string s)
        {
            for (char &c : s) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
            return s;
        }

        struct Url
        {
            std::string host, path;
            int port{443};
            bool ok{false};
        };

        Url parse_url(const std::string &url)
        {
            Url out;
            if (url.compare(0, 8, "https://") != 0) { return out; }
            const size_t hostStart = 8;
            const size_t pathStart = url.find('/', hostStart);
            std::string authority  = url.substr(hostStart, pathStart == std::string::npos ? std::string::npos : pathStart - hostStart);
            out.path               = pathStart == std::string::npos ? "/" : url.substr(pathStart);
            const size_t colon     = authority.find(':');
            if (colon != std::string::npos) { out.port = std::atoi(authority.substr(colon + 1).c_str()); authority = authority.substr(0, colon); }
            out.host = authority;
            out.ok   = !out.host.empty() && out.port > 0;
            return out;
        }
    } // namespace

    namespace
    {
        double now_ms() { return static_cast<double>(armTicksToNs(armGetSystemTick())) / 1e6; }
    }

    SslHttp::SslHttp(Lifecycle lifecycle) : m_lifecycle(std::move(lifecycle))
    {
        if (!m_lifecycle.open)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_ready = ensure_net();   // the app starts everything up front
        }
    }

    SslHttp::~SslHttp()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        shutdown_net();
    }

    bool SslHttp::ensure_net()
    {
        if (m_netUp) { return true; }
        struct Scope { const Lifecycle &l; explicit Scope(const Lifecycle &life) : l(life) { if (l.begin) { l.begin(); } } ~Scope() { if (l.end) { l.end(); } } } scope(m_lifecycle);
        if (m_lifecycle.open && !m_lifecycle.open()) { m_problem = "the network services could not start"; log("%s", m_problem.c_str()); return false; }
        // Two sessions: the context and one connection.
        const Result rc = sslInitialize(2);
        if (R_FAILED(rc)) { m_problem = "the console's TLS service could not start"; log("ssl initialize failed (0x%x)", rc); if (m_lifecycle.close) { m_lifecycle.close(); } return false; }
        const Result ctx = sslCreateContext(&m_context, SslVersion_Auto);
        if (R_FAILED(ctx)) { m_problem = "the console's TLS service could not start"; log("ssl context failed (0x%x)", ctx); sslExit(); if (m_lifecycle.close) { m_lifecycle.close(); } return false; }
        m_netUp = true;
        return true;
    }

    void SslHttp::shutdown_net()
    {
        drop();
        if (!m_netUp) { return; }
        sslContextClose(&m_context);
        sslExit();
        if (m_lifecycle.close) { m_lifecycle.close(); }
        m_netUp = false;
    }

    void SslHttp::release_if_idle(double seconds)
    {
        std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
        if (!lock.owns_lock() || !m_netUp) { return; }   // a request is running
        if (now_ms() - m_lastUse > seconds * 1000.0) { shutdown_net(); log("network services closed (idle)"); }
    }

    void SslHttp::drop()
    {
        if (m_open) { sslConnectionClose(&m_conn); m_open = false; }
        if (m_fd >= 0) { ::close(m_fd); m_fd = -1; }
    }

    bool SslHttp::connect_to(const std::string &host, int port)
    {
        drop();
        addrinfo hints{};
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *found   = nullptr;
        // "Try again" (the resolver is not ready yet, often just after the network request) is retried for a few seconds.
        int gai = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found);
        for (int again = 0; again < 3 && (gai == EAI_AGAIN || gai == EAI_SYSTEM || gai == 11); ++again)
        {
            if (again == 0) { log("address lookup for %s said try again; retrying", host.c_str()); }
            svcSleepThread(1'000'000'000LL);
            gai = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found);
        }
        if (gai == 0 && found) { /* resolved */ }
        if (gai != 0 || !found)
        {
            m_problem = "could not find " + host + " (" + gai_strerror(gai) + ", code " + std::to_string(gai) + ")";
            log("%s", m_problem.c_str());
            return false;
        }
        int fd = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
        if (fd < 0) { freeaddrinfo(found); m_problem = "no socket"; return false; }
        timeval timeout{30, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        const int rc = ::connect(fd, found->ai_addr, found->ai_addrlen);
        freeaddrinfo(found);
        if (rc != 0) { ::close(fd); m_problem = "could not connect to " + host; return false; }
        m_fd = fd;

        if (R_FAILED(sslContextCreateConnection(&m_context, &m_conn))) { drop(); m_problem = "could not start a TLS connection"; return false; }
        m_open = true;
        sslConnectionSetOption(&m_conn, SslOptionType_DoNotCloseSocket, true);   // this code keeps the socket and closes it itself
        const int out = socketSslConnectionSetSocketDescriptor(&m_conn, m_fd);
        if (out < 0 && errno != ENOENT) { drop(); m_problem = "could not hand the socket to the TLS service"; return false; }
        if (R_FAILED(sslConnectionSetHostName(&m_conn, host.c_str(), static_cast<u32>(host.size())))) { drop(); m_problem = "could not set the TLS host name"; return false; }
        if (R_FAILED(sslConnectionSetVerifyOption(&m_conn, SslVerifyOption_PeerCa | SslVerifyOption_HostName | SslVerifyOption_DateCheck))) { drop(); m_problem = "could not turn certificate checking on"; return false; }
        sslConnectionSetIoMode(&m_conn, SslIoMode_Blocking);
        const Result handshake = sslConnectionDoHandshake(&m_conn, nullptr, nullptr, nullptr, 0);
        if (R_FAILED(handshake))
        {
            char text[192];
            std::snprintf(text, sizeof(text), "TLS handshake with %s failed (0x%x); if the console's date or time is wrong, that is the usual cause", host.c_str(), handshake);
            drop();
            m_problem = text;
            log("%s", text);
            return false;
        }
        m_host = host;
        m_port = port;
        log("connected to %s (TLS handshake ok)", host.c_str());
        return true;
    }

    bool SslHttp::send_all(const char *data, size_t size)
    {
        size_t done = 0;
        while (done < size)
        {
            u32 wrote = 0;
            if (R_FAILED(sslConnectionWrite(&m_conn, data + done, static_cast<u32>(std::min<size_t>(size - done, 16384)), &wrote)) || wrote == 0) { return false; }
            done += wrote;
        }
        return true;
    }

    bool SslHttp::read_response(gss::HttpResponse &response, bool &mayRetry, bool &closeAfter)
    {
        char chunk[4096];
        auto more = [&](std::string &into) -> bool
        {
            u32 got = 0;
            if (R_FAILED(sslConnectionRead(&m_conn, chunk, sizeof(chunk), &got)) || got == 0) { return false; }
            into.append(chunk, got);
            return true;
        };
        return gss::read_http_response(more, response, mayRetry, closeAfter, MAX_BODY);
    }

    gss::HttpResponse SslHttp::perform(const gss::HttpRequest &requestIn)
    {
        gss::HttpResponse out = perform_once(requestIn);
        m_lastUse = now_ms();
        if (out.status == 0 || out.status >= 400) { log("http %s %s -> %d %s", requestIn.method.c_str(), requestIn.url.substr(0, 96).c_str(), out.status, out.error.c_str()); }
        return out;
    }

    gss::HttpResponse SslHttp::perform_once(const gss::HttpRequest &requestIn)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        gss::HttpResponse response;
        const double startedAt = now_ms();
        if (!ensure_net()) { m_ready = false; response.error = m_problem; return response; }
        m_ready = true;

        // Everything but the body is copied (a redirect changes the address and may drop the body); the body, which can be a quarter of a megabyte, is only pointed at.
        gss::HttpRequest request;
        request.method  = requestIn.method;
        request.url     = requestIn.url;
        request.headers = requestIn.headers;
        static const std::string noBody;
        const std::string *body = &requestIn.body;
        for (int redirects = 0; redirects < 4; ++redirects)
        {
            const Url url = parse_url(request.url);
            if (!url.ok) { response.error = "only https addresses are supported"; response.status = 0; return response; }

            bool done = false;
            for (int attempt = 0; attempt < 2 && !done; ++attempt)
            {
                if (!m_open || m_host != url.host || m_port != url.port)
                {
                    if (!connect_to(url.host, url.port)) { response.error = m_problem; response.status = 0; return response; }
                }
                std::string head = request.method + " " + url.path + " HTTP/1.1\r\nHost: " + url.host + "\r\nUser-Agent: GameSaveSync\r\nConnection: keep-alive\r\n";
                bool hasLength = false;
                for (const auto &[name, value] : request.headers) { head += name + ": " + value + "\r\n"; if (lower(name) == "content-length") { hasLength = true; } }
                if (!hasLength && (!body->empty() || request.method == "POST" || request.method == "PUT" || request.method == "PATCH")) { head += "Content-Length: " + std::to_string(body->size()) + "\r\n"; }
                head += "\r\n";
                gss::HttpResponse attemptResponse;
                bool mayRetry = true, closeAfter = false;
                if (send_all(head.data(), head.size()) && (body->empty() || send_all(body->data(), body->size())) &&
                    read_response(attemptResponse, mayRetry, closeAfter))
                {
                    response = std::move(attemptResponse);
                    if (closeAfter) { drop(); }
                    done = true;
                }
                else
                {
                    drop();   // a kept-alive connection can have gone stale; one retry on a fresh one
                    if (!mayRetry || attempt == 1) { response.status = 0; response.error = "the connection failed"; return response; }
                }
            }
            const bool redirect = response.status == 301 || response.status == 302 || response.status == 303 || response.status == 307 || response.status == 308;
            std::string location;
            for (const auto &[name, value] : response.headers) { if (name == "location") { location = value; } }
            if (!redirect || location.empty()) { return response; }
            request.url = location;
            if (response.status != 307 && response.status != 308) { request.method = "GET"; body = &noBody; }
            response = gss::HttpResponse{};
        }
        response.status = 0;
        response.error  = "too many redirects";
        return response;
    }
} // namespace gssnx
