#include "platform.hpp"
#include "gss/zstd.hpp"

#include "gss/json.hpp"
#include "gss/util.hpp"

#include <curl/curl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace gssdesktop
{
    void append_log(const std::string &pathIn, const std::string &component, const std::string &line)
    {
        static std::mutex mutex;
        std::lock_guard<std::mutex> lock(mutex);
        const std::string path = expand_home(pathIn);
        std::error_code error;
        if (fs::exists(path, error) && fs::file_size(path, error) > 96 * 1024)
        {
            fs::remove(path + ".1", error);
            fs::rename(path, path + ".1", error);
        }
        std::ofstream file(path, std::ios::app);
        if (!file) { return; }
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
        file << stamp << " [" << component << "] " << line << "\n";
    }

    std::string expand_home(const std::string &path)
    {
        if (path.empty() || path[0] != '~') { return path; }
        const char *home = std::getenv("HOME");
        return home ? std::string(home) + path.substr(1) : path;
    }

    // ---- files -----------------------------------------------------------------------------------------------

    bool PosixFiles::exists(const std::string &root_in)
    {
        const std::string root = expand_home(root_in);
        std::error_code error;
        return fs::exists(root, error);
    }

    bool PosixFiles::make_dirs(const std::string &root_in)
    {
        const std::string root = expand_home(root_in);
        std::error_code error;
        fs::create_directories(root, error);
        return !error;
    }

    bool PosixFiles::list(const std::string &root_in, std::vector<gss::FileEntry> &out)
    {
        const std::string root = expand_home(root_in);
        out.clear();
        std::error_code error;
        if (!fs::is_directory(root, error)) { return false; }
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            if (!it->is_regular_file(error) || it->is_symlink(error)) { continue; }
            struct stat info{};
            if (stat(it->path().c_str(), &info) != 0) { continue; }
            gss::FileEntry entry;
            entry.path  = fs::relative(it->path(), root, error).generic_string();
            entry.size  = static_cast<uint64_t>(info.st_size);
            entry.mtime = static_cast<int64_t>(info.st_mtime);
            out.push_back(std::move(entry));
        }
        return !error;
    }

    bool PosixFiles::read(const std::string &root_in, const std::string &path, std::string &out)
    {
        const std::string root = expand_home(root_in);
        std::ifstream file(fs::path(root) / path, std::ios::binary);
        if (!file) { return false; }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        out = buffer.str();
        return true;
    }

    namespace
    {
        class PosixReader : public gss::FileReader
        {
            public:
                PosixReader(std::ifstream file, uint64_t size) : m_file(std::move(file)), m_size(size) {}
                uint64_t size() const override { return m_size; }
                size_t read(char *buffer, size_t size) override
                {
                    m_file.read(buffer, static_cast<std::streamsize>(size));
                    return static_cast<size_t>(m_file.gcount());
                }

            private:
                std::ifstream m_file;
                uint64_t m_size;
        };
    } // namespace

    std::unique_ptr<gss::FileReader> PosixFiles::begin_read(const std::string &root_in, const std::string &path)
    {
        const fs::path target = fs::path(expand_home(root_in)) / path;
        std::error_code error;
        const uint64_t size = fs::file_size(target, error);
        if (error) { return nullptr; }
        std::ifstream file(target, std::ios::binary);
        if (!file) { return nullptr; }
        return std::make_unique<PosixReader>(std::move(file), size);
    }

    namespace
    {
        class PosixWriter : public gss::FileWriter
        {
            public:
                PosixWriter(fs::path target, fs::path temp, std::ofstream file) : m_target(std::move(target)), m_temp(std::move(temp)), m_file(std::move(file)) {}
                ~PosixWriter() override { abort(); }
                bool write(const char *data, size_t size) override { m_file.write(data, static_cast<std::streamsize>(size)); return static_cast<bool>(m_file); }
                bool commit() override
                {
                    if (!m_open) { return false; }
                    m_file.flush();
                    const bool ok = static_cast<bool>(m_file);
                    m_file.close();
                    m_open = false;
                    std::error_code error;
                    if (!ok) { fs::remove(m_temp, error); return false; }
                    fs::rename(m_temp, m_target, error);
                    if (error) { fs::remove(m_temp, error); return false; }
                    return true;
                }
                void abort() override
                {
                    if (!m_open) { return; }
                    m_file.close();
                    m_open = false;
                    std::error_code error;
                    fs::remove(m_temp, error);
                }

            private:
                fs::path m_target, m_temp;
                std::ofstream m_file;
                bool m_open{true};
        };
    } // namespace

    std::unique_ptr<gss::Scratch> PosixFiles::begin_scratch(const std::string &root_in, const std::string &path)
    {
        const fs::path target = fs::path(expand_home(root_in)) / path;
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        return gss::zstd::file_scratch(target.string());
    }

    std::unique_ptr<gss::FileWriter> PosixFiles::begin_write(const std::string &root_in, const std::string &path)
    {
        const fs::path target = fs::path(expand_home(root_in)) / path;
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        if (error) { return nullptr; }
        const fs::path temp = target.string() + ".gss-tmp";
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        if (!file) { return nullptr; }
        return std::make_unique<PosixWriter>(target, temp, std::move(file));
    }

    bool PosixFiles::write(const std::string &root_in, const std::string &path, const std::string &data)
    {
        const std::string root = expand_home(root_in);
        const fs::path target = fs::path(root) / path;
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        if (error) { return false; }
        const fs::path temp = target.string() + ".gss-tmp";
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file) { return false; }
            file.write(data.data(), static_cast<std::streamsize>(data.size()));
            file.flush();
            if (!file) { fs::remove(temp, error); return false; }
        }
        fs::rename(temp, target, error);          // atomic replace on the same file system
        if (error) { fs::remove(temp, error); return false; }
        return true;
    }

    bool PosixFiles::remove(const std::string &root_in, const std::string &path)
    {
        const std::string root = expand_home(root_in);
        std::error_code error;
        fs::remove(fs::path(root) / path, error);
        return !error;
    }

    bool PosixFiles::children(const std::string &dir_in, std::vector<gss::DirEntry> &out)
    {
        const std::string dir = expand_home(dir_in);
        out.clear();
        std::error_code error;
        if (!fs::is_directory(dir, error)) { return false; }
        for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            // One entry that cannot be looked at (a broken link, a name the file system will not give a type for) must not make the whole folder unreadable.
            std::error_code entryError;
            const bool isDir = it->is_directory(entryError);
            out.push_back({it->path().filename().string(), !entryError && isDir});
        }
        return !error;
    }

    // ---- http ------------------------------------------------------------------------------------------------

    namespace
    {
        size_t collect_body(char *data, size_t size, size_t count, void *out)
        {
            static_cast<std::string *>(out)->append(data, size * count);
            return size * count;
        }
        size_t collect_header(char *data, size_t size, size_t count, void *out)
        {
            const std::string line(data, size * count);
            const size_t colon = line.find(':');
            if (colon != std::string::npos)
            {
                std::string value = line.substr(colon + 1);
                while (!value.empty() && (value.front() == ' ')) { value.erase(value.begin()); }
                while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) { value.pop_back(); }
                static_cast<gss::Headers *>(out)->push_back({line.substr(0, colon), value});
            }
            return size * count;
        }
    } // namespace

    namespace
    {
        // One connection handle per thread, kept between requests so the TCP and TLS handshake happens once, not per request.
        struct CurlHandle
        {
            CURL *handle{curl_easy_init()};
            ~CurlHandle() { if (handle) { curl_easy_cleanup(handle); } }
        };
        CURL *thread_curl()
        {
            static thread_local CurlHandle holder;
            if (holder.handle) { curl_easy_reset(holder.handle); }
            return holder.handle;
        }
    } // namespace

    CurlHttp::CurlHttp() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    CurlHttp::~CurlHttp() { curl_global_cleanup(); }

    gss::HttpResponse CurlHttp::perform(const gss::HttpRequest &request)
    {
        gss::HttpResponse response;
        CURL *curl = thread_curl();
        if (!curl) { response.error = "curl could not start"; return response; }

        curl_slist *headers = nullptr;
        for (const auto &[name, value] : request.headers) { headers = curl_slist_append(headers, (name + ": " + value).c_str()); }
        std::string url = request.url;
        if (const char *base = std::getenv("GSS_GOOGLE_BASE"))   // test hook: send Google traffic to a local fake server
        {
            const std::string hosts[2][2] = {{"https://www.googleapis.com", "/www"}, {"https://oauth2.googleapis.com", "/oauth2"}};
            for (const auto &host : hosts)
            {
                if (url.compare(0, host[0].size(), host[0]) == 0) { url = std::string(base) + host[1] + url.substr(host[0].size()); break; }
            }
        }
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        if (request.method != "GET")
        {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
        }
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, collect_header);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response.headers);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "GameSaveSync");
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        if (!m_ca.empty()) { curl_easy_setopt(curl, CURLOPT_CAINFO, m_ca.c_str()); }      // verification stays ON

        const auto traceStart = std::chrono::steady_clock::now();
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);   // a connection that stops moving data is given up on after 25 s,
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 25L);   // not after the full timeout
        CURLcode code = CURLE_OK;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (attempt == 1)
            {
                // A kept-alive connection can go stale (Wi-Fi change, sleep): try once more on a fresh one.
                curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
                response.body.clear();
                response.headers.clear();
            }
            code = curl_easy_perform(curl);
            if (code == CURLE_OK) { break; }
        }
        if (code != CURLE_OK) { response.error = curl_easy_strerror(code); response.status = 0; }
        else
        {
            long status = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
            response.status = static_cast<int>(status);
        }
        curl_slist_free_all(headers);
        if (std::getenv("GSS_TRACE"))
        {
            const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - traceStart).count());
            std::fprintf(stderr, "[http] %s %s -> %d (%ld ms)\n", request.method.c_str(), request.url.substr(0, 100).c_str(), response.status, ms);
        }
        return response;
    }

    // ---- secrets ---------------------------------------------------------------------------------------------

    bool FileSecrets::get(const std::string &key, std::string &out)
    {
        std::ifstream file(m_path);
        if (!file) { return false; }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        gss::Json json;
        if (!gss::Json::parse(buffer.str(), json) || !json.has(key)) { return false; }
        out = json.get(key).str();
        return true;
    }

    bool FileSecrets::set(const std::string &key, const std::string &value)
    {
        gss::Json json = gss::Json::object();
        {
            std::ifstream file(m_path);
            if (file) { std::ostringstream buffer; buffer << file.rdbuf(); gss::Json::parse(buffer.str(), json); }
        }
        json.set(key, value);
        std::error_code error;
        fs::create_directories(fs::path(m_path).parent_path(), error);
        {
            std::ofstream file(m_path, std::ios::trunc);
            if (!file) { return false; }
        }
        chmod(m_path.c_str(), 0600);                // owner only, set before the secret is written
        std::ofstream file(m_path, std::ios::trunc);
        file << json.dump(true);
        return static_cast<bool>(file);
    }

    void FileSecrets::erase(const std::string &key)
    {
        std::string current;
        if (!get(key, current)) { return; }
        gss::Json json;
        std::ifstream file(m_path);
        std::ostringstream buffer;
        buffer << file.rdbuf();
        file.close();
        if (!gss::Json::parse(buffer.str(), json)) { return; }
        gss::Json rebuilt = gss::Json::object();
        for (const auto &[name, value] : json.members()) { if (name != key) { rebuilt.set(name, value); } }
        std::ofstream out(m_path, std::ios::trunc);
        out << rebuilt.dump(true);
    }

    // ---- clock and ui ----------------------------------------------------------------------------------------

    double SystemClock::now()
    {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::string SystemClock::stamp()
    {
        const auto tp      = std::chrono::system_clock::now();
        const std::time_t t = std::chrono::system_clock::to_time_t(tp);
        std::tm local{};
        localtime_r(&t, &local);
        char buffer[32];
        std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
        const int millis = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count() % 1000);
        char full[64];
        std::snprintf(full, sizeof(full), "%s-%03d", buffer, millis);
        // Two stamps in the same millisecond must still differ, and must still sort in time order.
        std::string result = full;
        if (result == m_last) { char extra[16]; std::snprintf(extra, sizeof(extra), "-%02d", ++m_dup); result += extra; }
        else { m_last = result; m_dup = 0; }
        return result;
    }

    void SystemClock::sleep(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }

    void ConsoleUi::message(gss::Level level, const std::string &text)
    {
        std::fprintf(level == gss::Level::Info ? stdout : stderr, "%s%s\n", level == gss::Level::Warning ? "warning: " : level == gss::Level::Error ? "error: " : "", text.c_str());
    }

    bool install_files(const std::string &root, const std::vector<gss::PackFile> &files, const std::string &lastFile, std::string &message)
    {
        namespace fs = std::filesystem;
        std::vector<std::pair<std::string, std::string>> staged;   // temp file -> target
        std::string last;
        auto undo = [&]() { for (const auto &s : staged) { std::error_code ec; fs::remove(s.first, ec); } };
        for (const gss::PackFile &f : files)
        {
            if (!gss::is_safe_relative_path(f.path)) { undo(); message = "the update names a file outside the app's folder"; return false; }
            const std::string target = root + "/" + f.path;
            std::error_code ec;
            fs::create_directories(fs::path(target).parent_path(), ec);
            if (ec) { undo(); message = "cannot write in " + root + " (" + ec.message() + ")"; return false; }
            const std::string temp = target + ".gss-new";
            {
                std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                out.write(f.data.data(), static_cast<std::streamsize>(f.data.size()));
                out.flush();
                if (!out) { undo(); fs::remove(temp, ec); message = "cannot write " + f.path + " (is the folder writable?)"; return false; }
            }
            chmod(temp.c_str(), static_cast<mode_t>(f.mode & 0777 ? f.mode & 0777 : 0644));
            staged.push_back({temp, target});
            if (f.path == lastFile) { last = target; }
        }
        // All files are written; now swap them in, the program last. A rename over an existing file is atomic.
        for (int pass = 0; pass < 2; ++pass)
        {
            for (const auto &s : staged)
            {
                const bool isLast = s.second == last;
                if ((pass == 0) == isLast) { continue; }
                if (isLast) { const std::string prev = s.second + ".prev"; std::error_code ec; fs::remove(prev, ec); ::link(s.second.c_str(), prev.c_str()); }   // keep the old program when possible
                if (std::rename(s.first.c_str(), s.second.c_str()) != 0) { message = "could not put " + s.second + " in place"; return false; }
            }
        }
        message = "installed " + std::to_string(files.size()) + " files";
        return true;
    }
} // namespace gssdesktop
