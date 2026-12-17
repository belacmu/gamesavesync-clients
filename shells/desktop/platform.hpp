// Desktop adapters (Mac, Linux, Steam Deck, Knulli): POSIX files, libcurl, a secrets file, the system clock.
#pragma once
#include "gss/adapters.hpp"
#include "gss/update.hpp"

#include <string>

namespace gssdesktop
{
    class PosixFiles : public gss::FileAccess
    {
        public:
            std::unique_ptr<gss::Scratch> begin_scratch(const std::string &root, const std::string &path) override;
            bool exists(const std::string &root) override;
            bool make_dirs(const std::string &root) override;
            bool list(const std::string &root, std::vector<gss::FileEntry> &out) override;
            bool read(const std::string &root, const std::string &path, std::string &out) override;
            bool write(const std::string &root, const std::string &path, const std::string &data) override;
            bool remove(const std::string &root, const std::string &path) override;
            std::unique_ptr<gss::FileReader> begin_read(const std::string &root, const std::string &path) override;
            std::unique_ptr<gss::FileWriter> begin_write(const std::string &root, const std::string &path) override;
            bool children(const std::string &dir, std::vector<gss::DirEntry> &out) override;
    };

    class CurlHttp : public gss::Http
    {
        public:
            CurlHttp();
            ~CurlHttp() override;
            /// Path to a CA bundle, for systems whose libcurl does not know where to look (small Linux handhelds).
            void set_ca_bundle(const std::string &path) { m_ca = path; }
            gss::HttpResponse perform(const gss::HttpRequest &request) override;

        private:
            std::string m_ca;
    };

    /// Secrets in one JSON file with owner-only permissions. Keychain or Secret Service can replace this later.
    class FileSecrets : public gss::SecretStore
    {
        public:
            explicit FileSecrets(std::string path) : m_path(std::move(path)) {}
            bool get(const std::string &key, std::string &out) override;
            bool set(const std::string &key, const std::string &value) override;
            void erase(const std::string &key) override;

        private:
            std::string m_path;
    };

    class SystemClock : public gss::Clock
    {
        public:
            double now() override;
            std::string stamp() override;
            void sleep(double seconds) override;

        private:
            std::string m_last;
            int m_dup{0};
    };

    class ConsoleUi : public gss::Ui
    {
        public:
            void message(gss::Level level, const std::string &text) override;
    };

    std::string expand_home(const std::string &path);

    /// Appends a timestamped line to a log file, rotating it at 96 KB (path.1 keeps the previous generation).
    void append_log(const std::string &path, const std::string &component, const std::string &line);

    /// Puts an update's files under `root` safely: every file is first written next to its target (permissions kept), then renamed into
    /// place, `lastFile` (the program) after all the others. The old program is kept as <name>.prev when the file system allows it.
    /// Nothing is touched if a file cannot be written. Paths that escape `root` are refused.
    bool install_files(const std::string &root, const std::vector<gss::PackFile> &files, const std::string &lastFile, std::string &message);
} // namespace gssdesktop
