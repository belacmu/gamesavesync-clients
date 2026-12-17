// A tiny real HTTP server (localhost, one request per connection) that answers with FakeDrive. It lets the real curl
// adapter and the real DriveCloud talk over actual sockets, with faults a network really produces.
#pragma once
#include "../testsupport/fakedrive.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace gss
{
    class FakeDriveServer
    {
        public:
            FakeDrive drive;                       // guarded by `lock` while the server runs
            std::mutex lock;
            // Faults, applied to the next N requests (any path), in this order of priority.
            std::atomic<int> drop_next{0};         // close the connection without answering
            std::atomic<int> truncate_next{0};     // promise a long body, send half, close
            std::atomic<int> stall_ms{0};          // wait this long before answering (every request while > 0)
            std::atomic<int> requests{0};

            bool start();                          // false if it could not listen
            void stop();
            ~FakeDriveServer() { stop(); }
            int port() const { return m_port; }
            std::thread::id thread_id() const { return m_thread.get_id(); }   // lets a test tell the server's allocations from the program under test
            std::string base() const { return "http://127.0.0.1:" + std::to_string(m_port); }

        private:
            void run();
            void handle(int client);
            int m_listen{-1};
            int m_port{};
            std::atomic<bool> m_stop{false};
            std::thread m_thread;
    };
} // namespace gss
