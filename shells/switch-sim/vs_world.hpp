// The simulated console around the real job: processes, network, accounts, save data, services, clock.
// The implementation (vs_world.cpp) is strict: every rule the console enforced against us is checked, and a broken rule is
// recorded in `violations` so a test can fail on it.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace vs
{
    struct Done {};                        // thrown in the job's main thread when the scripted time is over

    struct World
    {
        std::mutex lock;

        // ---- time: virtual seconds that run `scale` times faster than real time ----
        double scale{60};
        std::chrono::steady_clock::time_point began;
        double end_at{600};
        std::thread::id main_thread;
        struct Event { double at; std::function<void()> fn; bool fired{false}; };
        std::vector<Event> events;
        double now();
        void at(double seconds, std::function<void()> fn);
        void run_due_events();

        // ---- the console's state (change these from events) ----
        bool home_up{false};
        std::string title;                  // running game, 16 hex digits, "" for none
        bool net_up{false};
        bool charging{true};
        int battery{80};
        bool application_account_allowed{false};   // a background process may not use the application flavour of the account service
        int user_count{1};                  // users on the console; user 0 is the one with saves unless a test says otherwise
        bool commit_fails{false};
        size_t journal_limit{0};            // the save's journal: a commit may only make this many bytes of changes permanent at once (0 = unlimited)
        int journal_overflows{0};           // commits the console refused because too much had piled up
        bool clock_wrong{false};            // the console's date is wrong: certificates look expired, so a checked handshake fails
        int server_port{0};                 // where "google" really is (the fake server)

        // ---- what the job did (rules and counters) ----
        int sm_sessions{0};
        std::set<std::string> services;      // services currently initialised
        std::vector<std::string> violations;
        int dns_ok{0}, dns_refused_sm_closed{0}, dns_refused_offline{0};
        int handshakes{0}, mounts{0}, commits{0}, unmounts_uncommitted{0}, tls_connections_open{0};
        std::atomic<size_t> heap_now{0};
        std::atomic<size_t> heap_peak{0};
        std::atomic<size_t> job_peak{0};     // the job's own peak, taken when it stops (the test's checks afterwards must not count)
        // Memory used by the test itself (the fake Mac, the fake Google server, the checks) is not the job's: it is left out of heap_now and heap_peak.
        std::thread::id harness_threads[8];
        std::atomic<int> harness_count{0};
        void mark_harness_thread(std::thread::id id) { const int i = harness_count++; if (i < 8) { harness_threads[i] = id; } }

        void violate(const std::string &what);
        /// A game starts. It needs its save to itself: a process still holding the save open breaks it on the console.
        void start_game(const std::string &titleHex);

        // ---- save data ----
        std::string root;                    // the world directory: "sdmc:" and "gsssave:" are folders inside it
        std::string save_dir(const std::string &titleHex, int user) const;
        void put_save(const std::string &titleHex, int user, const std::map<std::string, std::string> &files);
        std::map<std::string, std::string> read_save(const std::string &titleHex, int user);
        std::string sd_path(const std::string &path) const { return root + "/sdmc:/" + path; }

        std::map<int, std::pair<std::string, int>> opened;   // file-system handle -> (title, user)
        int next_fs{1};
        bool mounted{false};
        std::string mounted_title;
        int mounted_user{-1};
        int last_user_mounted{-1};          // the user whose save was mounted most recently
    };

    World &world();
    /// Fresh world in a new empty directory (the process changes into it). Call before anything else, in a fresh process.
    void reset(const std::string &directory);
    void quiet();                           // stop and start nothing; reserved
} // namespace vs
