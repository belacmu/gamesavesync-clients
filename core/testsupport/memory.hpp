// In-memory adapters for tests and for desktop experiments. Not for production use.
#pragma once
#include "gss/adapters.hpp"

#include <map>
#include <mutex>
#include <set>

namespace gss
{
    /// A fake disk: "root/path" -> contents.
    class MemoryFiles : public FileAccess
    {
        public:
            /// A test thread and the app's worker thread use the same fake disk: every call takes this lock, and a test that walks `data` itself takes it too.
            mutable std::recursive_mutex lock;
            std::map<std::string, std::string> data;  // key is root + "/" + path
            std::set<std::string> roots;
            std::map<std::string, int64_t> mtimes;   // bumped on every write or put
            int64_t clock{1'700'000'000};
            int releases{0};                         // how many times the core said it was done with a root
            void release(const std::string &) override { std::lock_guard<std::recursive_mutex> guard(lock); ++releases; }
            int reopens{0};                          // how many times the core asked to read the root back from storage
            void reopen(const std::string &) override { std::lock_guard<std::recursive_mutex> guard(lock); ++reopens; }
            int reads{0};                            // how many file reads happened
            std::map<std::string, int> reads_by_root;
            bool fail_writes{false};
            std::set<std::string> unreadable;   // files (root + "/" + path) that are there but cannot be read
            int writes_until_failure{-1};   // -1 = never; N = the (N+1)th write fails

            bool exists(const std::string &root) override;
            bool make_dirs(const std::string &root) override { std::lock_guard<std::recursive_mutex> guard(lock); roots.insert(root); return true; }
            bool list(const std::string &root, std::vector<FileEntry> &out) override;
            bool read(const std::string &root, const std::string &path, std::string &out) override;
            bool write(const std::string &root, const std::string &path, const std::string &contents) override;
            bool remove(const std::string &root, const std::string &path) override;
            std::unique_ptr<FileReader> begin_read(const std::string &root, const std::string &path) override;
            std::unique_ptr<FileWriter> begin_write(const std::string &root, const std::string &path) override;
            bool children(const std::string &dir, std::vector<DirEntry> &out) override;
            void put(const std::string &root, const std::string &path, const std::string &contents) { std::lock_guard<std::recursive_mutex> guard(lock); roots.insert(root); data[root + "/" + path] = contents; mtimes[root + "/" + path] = ++clock; }
    };

    class FakeClock : public Clock
    {
        public:
            double time{1'700'000'000.0};
            int counter{0};
            double now() override { return time; }
            std::string stamp() override;
    };

    class MemorySecrets : public SecretStore
    {
        public:
            std::map<std::string, std::string> values;
            bool get(const std::string &key, std::string &out) override { auto f = values.find(key); if (f == values.end()) { return false; } out = f->second; return true; }
            bool set(const std::string &key, const std::string &value) override { values[key] = value; return true; }
            void erase(const std::string &key) override { values.erase(key); }
    };

    class CollectingUi : public Ui
    {
        public:
            std::vector<std::pair<Level, std::string>> messages;
            void message(Level level, const std::string &text) override { messages.emplace_back(level, text); }
    };
} // namespace gss
