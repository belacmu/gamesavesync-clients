// HTTPS through the console's own TLS service (libnx `ssl`), so no TLS library lives in our memory.
// Certificate checking is on (the console's built-in CA store, which has the Google roots on firmware 11 and later).
#pragma once
#include "gss/adapters.hpp"

#include <switch.h>

#include <functional>
#include <mutex>
#include <string>

namespace gssnx
{
    class SslHttp : public gss::Http
    {
        public:
            /// With no lifecycle the TLS service and sockets are expected to be up already (the app). With one, they are
            /// opened on the first request and closed again by release_if_idle() (the background job keeps no service
            /// sessions open while it has nothing to do).
            struct Lifecycle
            {
                std::function<void()> begin;   // brackets everything that starts a service (a service-manager session is needed)
                std::function<void()> end;
                std::function<bool()> open;    // starts the sockets
                std::function<void()> close;
            };
            explicit SslHttp(Lifecycle lifecycle = Lifecycle());
            ~SslHttp() override;
            /// Closes the connection, the TLS context and the services if nothing was requested for `seconds`.
            void release_if_idle(double seconds);
            gss::HttpResponse perform(const gss::HttpRequest &request) override;
            /// False if the TLS service could not start (the app then says so instead of failing every request).
            bool ready() const { return m_ready; }
            /// Plain words for the last connection problem, for the log.
            std::string last_problem() const { return m_problem; }

        private:
            gss::HttpResponse perform_once(const gss::HttpRequest &request);
            bool ensure_net();
            void shutdown_net();
            bool connect_to(const std::string &host, int port);
            void drop();
            bool send_all(const char *data, size_t size);
            /// Reads one response; returns false if the connection failed before any byte arrived (worth one retry).
            bool read_response(gss::HttpResponse &response, bool &mayRetry, bool &closeAfter);

            Lifecycle m_lifecycle;
            bool m_netUp{false};
            double m_lastUse{0};
            bool m_ready{true};
            SslContext m_context{};
            SslConnection m_conn{};
            int m_fd{-1};
            bool m_open{false};
            std::string m_host;
            int m_port{0};
            std::string m_problem;
            std::mutex m_mutex;
    };
} // namespace gssnx
