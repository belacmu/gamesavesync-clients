#include "adapters.hpp"
#include "gss/zstd.hpp"
#include "log.hpp"

#include "gss/cloud.hpp"
#include "gss/json.hpp"

#include <switch.h>

#ifndef GSS_NO_CURL
#include <curl/curl.h>
#endif

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <ctime>

namespace gssnx
{
    namespace
    {
        std::string join(const std::string &root, const std::string &path)
        {
            if (path.empty()) { return root; }
            return (!root.empty() && root.back() == '/') ? root + path : root + "/" + path;
        }


        // ---- real Switch save data ----------------------------------------------------------------------------------
        // A save-data location is written "nxsave:<title id hex>" (or "nxsave:<title id hex>:<user id hex>"). It is mounted as
        // "gsssave:" on first use. With no user given, the first user that has a save for the title is used.
        constexpr const char *SAVE_DEVICE = "gsssave";
        std::mutex g_saveMutex;
        std::function<void()> g_scopeBegin, g_scopeEnd;
        std::string g_mountedKey;
        std::string g_preferredUser;   // 32 hex digits, or empty for "the first user that has the save"
        std::function<bool(u64)> g_mountGuard;   // true when this title is running right now: its save must not be mounted (a game could not open it)

        bool is_save_root(const std::string &root) { return root.compare(0, 7, "nxsave:") == 0; }

        bool mount_save(const std::string &root)
        {
            std::lock_guard<std::mutex> lock(g_saveMutex);
            if (g_mountedKey == root) { return true; }
            if (!g_mountedKey.empty()) { fsdevUnmountDevice(SAVE_DEVICE); g_mountedKey.clear(); }

            const std::string spec = root.substr(7);
            const size_t colon     = spec.find(':');
            const u64 titleId      = std::strtoull(spec.substr(0, colon).c_str(), nullptr, 16);
            if (titleId == 0) { return false; }
            // Ask again, now, whether the game is running (the main loop only looks once a second): a game started a moment ago must find its save free.
            if (g_mountGuard && g_mountGuard(titleId)) { log("save data %s: its game is running; not mounting", root.c_str()); return false; }

            // The account service is only needed to learn which users exist, so it is opened and closed again right here:
            // a long-running job keeps no service session it is not using.
            AccountUid users[ACC_USER_LIST_SIZE]{};
            s32 total = 0;
            AccountUid preselected{};
            bool havePreselected = false;
            {
                if (g_scopeBegin) { g_scopeBegin(); }
                Result rc = accountInitialize(AccountServiceType_Application);
                if (R_FAILED(rc))
                {
                    // A process that is not an application (the background job) may not be allowed acc:u0; the system flavour lists users too.
                    log("save data %s: account service (application) failed (0x%x); trying the system one", root.c_str(), rc);
                    rc = accountInitialize(AccountServiceType_System);
                }
                Result listed = rc;
                if (R_SUCCEEDED(rc))
                {
                    listed          = accountListAllUsers(users, ACC_USER_LIST_SIZE, &total);
                    havePreselected = R_SUCCEEDED(accountGetPreselectedUser(&preselected));
                    accountExit();
                }
                if (g_scopeEnd) { g_scopeEnd(); }
                if (R_FAILED(listed)) { log("save data %s: account service failed (0x%x)", root.c_str(), listed); return false; }
            }
            // The user the console preselected (a game or hbmenu started for one profile) goes first; a background job has none.
            if (havePreselected)
            {
                for (s32 i = 1; i < total; ++i)
                {
                    if (users[i].uid[0] == preselected.uid[0] && users[i].uid[1] == preselected.uid[1]) { std::swap(users[0], users[i]); break; }
                }
            }
            for (s32 i = 0; i < total; ++i)
            {
                char idText[40];
                std::snprintf(idText, sizeof(idText), "%016llx%016llx", static_cast<unsigned long long>(users[i].uid[0]), static_cast<unsigned long long>(users[i].uid[1]));
                const std::string wanted = colon != std::string::npos ? spec.substr(colon + 1) : g_preferredUser;   // a user named in the location wins over the chosen profile
                if (!wanted.empty() && wanted != idText) { continue; }
                FsSaveDataAttribute attr{};
                attr.application_id = titleId;
                attr.uid            = users[i];
                attr.save_data_type = FsSaveDataType_Account;
                FsFileSystem fs;
                const Result opened = fsOpenSaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
                if (R_FAILED(opened)) { log("save data %s: user %d of %d: open failed (0x%x)", root.c_str(), static_cast<int>(i) + 1, static_cast<int>(total), opened); continue; }
                if (fsdevMountDevice(SAVE_DEVICE, fs) < 0) { log("save data %s: user %d: mount failed", root.c_str(), static_cast<int>(i) + 1); continue; }
                g_mountedKey = root;
                log("save data %s: mounted for user %d of %d", root.c_str(), static_cast<int>(i) + 1, static_cast<int>(total));
                return true;
            }
            log("save data %s: no user has this save (%d users checked%s)", root.c_str(), static_cast<int>(total), g_preferredUser.empty() ? "" : "; only the chosen profile is used");
            return false;
        }

        /// The real path for a root, mounting save data if needed; "" if it cannot be reached.
        std::string real_root(const std::string &root)
        {
            if (!is_save_root(root)) { return root; }
            return mount_save(root) ? std::string(SAVE_DEVICE) + ":/" : std::string();
        }

        /// Save data only keeps what is committed; call after every change. False if the console refused the commit (the change is then not kept).
        bool commit_if_save(const std::string &root)
        {
            if (!is_save_root(root)) { return true; }
            const Result committed = fsdevCommitDevice(SAVE_DEVICE);
            if (R_FAILED(committed)) { log("save data commit failed (0x%x)", committed); return false; }
            return true;
        }

        // The save's journal only holds so many bytes of uncommitted changes (under 1 MB on some games); a commit of more than that fails. A
        // file is therefore committed as it is written, in pieces this size (far below any retail game's journal; a commit costs only a few milliseconds).
        constexpr size_t SAVE_COMMIT_CHUNK = 64 * 1024;

        bool make_dirs_path(const std::string &path)
        {
            // Create every folder along the way: "sdmc:/a/b/c" makes "sdmc:/a", then "sdmc:/a/b", then "sdmc:/a/b/c".
            size_t start = path.find(":/");
            start        = start == std::string::npos ? 0 : start + 2;
            for (size_t i = start; i <= path.size(); ++i)
            {
                if (i == path.size() || path[i] == '/')
                {
                    const std::string part = path.substr(0, i);
                    if (!part.empty() && !is_dir(part) && mkdir(part.c_str(), 0777) != 0 && !is_dir(part)) { return false; }
                }
            }
            return true;
        }

        void walk(const std::string &base, const std::string &relative, std::vector<gss::FileEntry> &out, int depth)
        {
            if (depth > 16) { return; }
            DIR *handle = opendir(join(base, relative).c_str());
            if (!handle) { return; }
            while (dirent *entry = readdir(handle))
            {
                const std::string name = entry->d_name;
                if (name == "." || name == "..") { continue; }
                const std::string rel  = relative.empty() ? name : relative + "/" + name;
                struct stat info{};
                if (stat(join(base, rel).c_str(), &info) != 0) { continue; }
                if (S_ISDIR(info.st_mode)) { walk(base, rel, out, depth + 1); }
                else if (S_ISREG(info.st_mode))
                {
                    if (name.size() > 8 && name.compare(name.size() - 8, 8, ".gss-tmp") == 0) { continue; }
                    out.push_back({rel, static_cast<uint64_t>(info.st_size), static_cast<int64_t>(info.st_mtime)});
                }
            }
            closedir(handle);
        }
    } // namespace

    bool is_dir(const std::string &path)
    {
        struct stat info{};
        return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
    }

    std::string read_text_file(const std::string &path)
    {
        std::string out;
        if (FILE *file = std::fopen(path.c_str(), "rb"))
        {
            char buffer[4096];
            size_t count;
            while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) { out.append(buffer, count); }
            std::fclose(file);
        }
        return out;
    }

    bool list_folder(const std::string &path, std::vector<gss::CloudEntry> &out)
    {
        out.clear();
        DIR *handle = opendir(path.c_str());
        if (!handle) { return false; }
        while (dirent *entry = readdir(handle))
        {
            const std::string name = entry->d_name;
            if (name == "." || name == "..") { continue; }
            out.push_back({name, is_dir(path + "/" + name)});
        }
        closedir(handle);
        return true;
    }

    // ---- files -----------------------------------------------------------------------------------------------

    bool SdFiles::exists(const std::string &rootIn)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return false; }
        struct stat info{};
        return stat(root.c_str(), &info) == 0;
    }

    void SdFiles::reopen(const std::string &root)
    {
        if (!is_save_root(root)) { return; }
        // Unmount and mount the save again so the next read comes from what the console really stored.
        {
            std::lock_guard<std::mutex> lock(g_saveMutex);
            if (g_mountedKey == root) { fsdevUnmountDevice(SAVE_DEVICE); g_mountedKey.clear(); log("save data %s: unmounted to read it back", root.c_str()); }
        }
        real_root(root);
    }

    void SdFiles::release(const std::string &root)
    {
        if (!is_save_root(root)) { return; }
        // Nothing may keep a game's save open: the game could not open its own save while this process holds it.
        std::lock_guard<std::mutex> lock(g_saveMutex);
        if (g_mountedKey == root) { fsdevUnmountDevice(SAVE_DEVICE); g_mountedKey.clear(); }
    }

    bool SdFiles::make_dirs(const std::string &root)
    {
        if (is_save_root(root)) { return !real_root(root).empty(); }
        return make_dirs_path(root);
    }

    bool SdFiles::list(const std::string &rootIn, std::vector<gss::FileEntry> &out)
    {
        out.clear();
        const std::string root = real_root(rootIn);
        if (root.empty() || !is_dir(root)) { return false; }
        walk(root, "", out, 0);
        return true;
    }

    bool SdFiles::read(const std::string &rootIn, const std::string &path, std::string &out)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return false; }
        FILE *file = std::fopen(join(root, path).c_str(), "rb");
        if (!file) { return false; }
        out.clear();
        char buffer[8192];
        size_t count;
        while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) { out.append(buffer, count); }
        const bool ok = !std::ferror(file);
        std::fclose(file);
        return ok;
    }

    namespace
    {
        class SdReader : public gss::FileReader
        {
            public:
                SdReader(FILE *file, uint64_t size) : m_file(file), m_size(size) {}
                ~SdReader() override { if (m_file) { std::fclose(m_file); } }
                uint64_t size() const override { return m_size; }
                size_t read(char *buffer, size_t size) override { return m_file ? std::fread(buffer, 1, size, m_file) : 0; }

            private:
                FILE *m_file;
                uint64_t m_size;
        };
    } // namespace

    std::unique_ptr<gss::FileReader> SdFiles::begin_read(const std::string &rootIn, const std::string &path)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return nullptr; }
        FILE *file = std::fopen(join(root, path).c_str(), "rb");
        if (!file) { return nullptr; }
        std::fseek(file, 0, SEEK_END);
        const long end = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (end < 0) { std::fclose(file); return nullptr; }
        return std::make_unique<SdReader>(file, static_cast<uint64_t>(end));
    }

    namespace
    {
        // Writes a temporary file next to the target; commit() swaps it in. On the SD card the old file is removed just before
        // the rename (FAT cannot rename over an existing file); on save data the device is committed afterwards.
        class SdWriter : public gss::FileWriter
        {
            public:
                SdWriter(std::string target, std::string temp, FILE *file, std::string rootIn) : m_target(std::move(target)), m_temp(std::move(temp)), m_file(file), m_root(std::move(rootIn)) {}
                ~SdWriter() override { abort(); }
                bool write(const char *data, size_t size) override
                {
                    if (!m_file) { return false; }
                    if (std::fwrite(data, 1, size, m_file) != size) { return false; }
                    m_pending += size;
                    if (m_saveData && m_pending >= SAVE_COMMIT_CHUNK) { return flush_to_save(); }
                    return true;
                }
                bool commit() override
                {
                    if (!m_file) { return false; }
                    const bool closed = std::fclose(m_file) == 0;
                    m_file = nullptr;
                    if (!closed) { std::remove(m_temp.c_str()); return false; }
                    // The finished copy is made permanent first, so that swapping it in (removing the old file, renaming) is a small change on its own.
                    if (m_saveData && m_pending > 0 && !commit_if_save(m_root)) { std::remove(m_temp.c_str()); return false; }
                    std::remove(m_target.c_str());
                    if (std::rename(m_temp.c_str(), m_target.c_str()) != 0) { return false; }
                    return commit_if_save(m_root);
                }
                void abort() override
                {
                    if (!m_file) { return; }
                    std::fclose(m_file);
                    m_file = nullptr;
                    std::remove(m_temp.c_str());
                }

            private:
                // Makes what has been written so far permanent: close the file, commit, and carry on appending (as other save managers do).
                bool flush_to_save()
                {
                    const bool closed = std::fclose(m_file) == 0;
                    m_file = nullptr;
                    if (!closed || !commit_if_save(m_root)) { std::remove(m_temp.c_str()); return false; }
                    m_pending = 0;
                    m_file = std::fopen(m_temp.c_str(), "ab");
                    if (!m_file) { std::remove(m_temp.c_str()); return false; }
                    return true;
                }

                std::string m_target, m_temp;
                FILE *m_file;
                std::string m_root;
                bool m_saveData{is_save_root(m_root)};
                size_t m_pending{0};
        };
    } // namespace

    std::unique_ptr<gss::Scratch> SdFiles::begin_scratch(const std::string &rootIn, const std::string &path)
    {
        if (is_save_root(rootIn)) { return nullptr; }   // scratch work belongs on the card, never in a game's save
        const std::string target = join(rootIn, path);
        const size_t slash       = target.find_last_of('/');
        if (slash != std::string::npos && !make_dirs_path(target.substr(0, slash))) { return nullptr; }
        return gss::zstd::file_scratch(target);
    }

    std::unique_ptr<gss::FileWriter> SdFiles::begin_write(const std::string &rootIn, const std::string &path)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return nullptr; }
        const std::string target = join(root, path);
        const size_t slash       = target.find_last_of('/');
        if (slash != std::string::npos && !make_dirs_path(target.substr(0, slash))) { return nullptr; }
        const std::string temp = target + ".gss-tmp";
        FILE *file             = std::fopen(temp.c_str(), "wb");
        if (!file) { return nullptr; }
        return std::make_unique<SdWriter>(target, temp, file, rootIn);
    }

    bool SdFiles::write(const std::string &rootIn, const std::string &path, const std::string &data)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return false; }
        const std::string target = join(root, path);
        const size_t slash       = target.find_last_of('/');
        if (slash != std::string::npos && !make_dirs_path(target.substr(0, slash))) { return false; }

        if (is_save_root(rootIn))
        {
            // A big file is written the way bundle files are (committed in pieces, swapped in at the end): one commit of more than the journal holds fails.
            if (data.size() > SAVE_COMMIT_CHUNK)
            {
                auto big = begin_write(rootIn, path);
                return big && big->write(data.data(), data.size()) && big->commit();
            }
            // Save data is journaled: nothing is final until it is committed, so write in place and commit once it is complete.
            FILE *direct = std::fopen(target.c_str(), "wb");
            if (!direct) { return false; }
            const bool done   = std::fwrite(data.data(), 1, data.size(), direct) == data.size();
            const bool closed = std::fclose(direct) == 0;
            if (!done || !closed) { return false; }
            return commit_if_save(rootIn);
        }

        // Write a temporary file first. The SD card's file system cannot rename over an existing file, so the old
        // file is removed just before the rename; if that is ever interrupted, the complete new data is still in
        // the .gss-tmp file next to it.
        const std::string temp = target + ".gss-tmp";
        FILE *file             = std::fopen(temp.c_str(), "wb");
        if (!file) { return false; }
        const bool written = std::fwrite(data.data(), 1, data.size(), file) == data.size();
        const bool closed  = std::fclose(file) == 0;
        if (!written || !closed) { std::remove(temp.c_str()); return false; }
        std::remove(target.c_str());
        if (std::rename(temp.c_str(), target.c_str()) != 0) { return false; }
        return true;
    }

    bool SdFiles::remove(const std::string &rootIn, const std::string &path)
    {
        const std::string root = real_root(rootIn);
        if (root.empty()) { return false; }
        const bool removed = std::remove(join(root, path).c_str()) == 0 || !exists(join(root, path));
        const bool kept    = commit_if_save(rootIn);
        const bool ok      = removed && kept;
        if (!ok) { log("remove failed: %s/%s", rootIn.c_str(), path.c_str()); }
        return ok;
    }

    bool SdFiles::children(const std::string &dir, std::vector<gss::DirEntry> &out)
    {
        out.clear();
        DIR *handle = opendir(dir.c_str());
        if (!handle) { return false; }
        while (dirent *entry = readdir(handle))
        {
            const std::string name = entry->d_name;
            if (name == "." || name == "..") { continue; }
            out.push_back({name, is_dir(dir + "/" + name)});
        }
        closedir(handle);
        return true;
    }

#ifndef GSS_NO_CURL
    // ---- http ------------------------------------------------------------------------------------------------

    namespace
    {
        size_t collect_body(char *data, size_t size, size_t count, void *out)
        {
            static_cast<std::string *>(out)->append(data, size * count);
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
        curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        if (request.method != "GET")
        {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
        }
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "GameSaveSync");
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");         // certificate checking stays ON
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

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
        if (code != CURLE_OK) { response.error = curl_easy_strerror(code); }
        else
        {
            long status = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
            response.status = static_cast<int>(status);
        }
        curl_slist_free_all(headers);
        return response;
    }

    // ---- secrets ---------------------------------------------------------------------------------------------
#endif

    bool SdSecrets::get(const std::string &key, std::string &out)
    {
        gss::Json json;
        if (!gss::Json::parse(read_text_file(m_path), json) || !json.has(key)) { return false; }
        out = json.get(key).str();
        return true;
    }

    bool SdSecrets::set(const std::string &key, const std::string &value)
    {
        gss::Json json = gss::Json::object();
        gss::Json::parse(read_text_file(m_path), json);
        json.set(key, value);
        SdFiles files;
        const size_t slash = m_path.find_last_of('/');
        return files.write(m_path.substr(0, slash), m_path.substr(slash + 1), json.dump(true));
    }

    void SdSecrets::erase(const std::string &key)
    {
        gss::Json json;
        if (!gss::Json::parse(read_text_file(m_path), json) || !json.has(key)) { return; }
        gss::Json rebuilt = gss::Json::object();
        for (const auto &[name, value] : json.members()) { if (name != key) { rebuilt.set(name, value); } }
        SdFiles files;
        const size_t slash = m_path.find_last_of('/');
        files.write(m_path.substr(0, slash), m_path.substr(slash + 1), rebuilt.dump(true));
    }

    // ---- clock -----------------------------------------------------------------------------------------------

#ifdef GSS_SIM
    double ConsoleClock::now() { return vs_wall_now(); }   // the Mac simulator runs the console's clock faster than real time
#else
    double ConsoleClock::now() { return static_cast<double>(std::time(nullptr)); }
#endif

    std::string ConsoleClock::stamp()
    {
        const std::time_t t = std::time(nullptr);
        std::tm local{};
        localtime_r(&t, &local);
        char buffer[32];
        std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
        const unsigned millis = static_cast<unsigned>(armTicksToNs(armGetSystemTick()) / 1'000'000ULL) % 1000;
        char full[64];
        std::snprintf(full, sizeof(full), "%s-%03u", buffer, millis);
        std::string result = full;
        if (result == m_last) { char extra[16]; std::snprintf(extra, sizeof(extra), "-%02d", ++m_dup); result += extra; }
        else { m_last = result; m_dup = 0; }
        return result;
    }

    void ConsoleClock::sleep(double seconds) { svcSleepThread(static_cast<s64>(seconds * 1e9)); }

    void set_service_scope(std::function<void()> begin, std::function<void()> end)
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        g_scopeBegin = std::move(begin);
        g_scopeEnd   = std::move(end);
    }

    bool replace_file(const std::string &target, const std::string &data, std::string &error)
    {
        const std::string fresh = target + ".gss-new", old = target + ".old";
        FILE *out = std::fopen(fresh.c_str(), "wb");
        if (!out) { error = "cannot write " + fresh; return false; }
        const bool written = std::fwrite(data.data(), 1, data.size(), out) == data.size();
        const bool closed  = std::fclose(out) == 0;
        if (!written || !closed) { std::remove(fresh.c_str()); error = "the SD card refused the new file (is it full?)"; return false; }
        std::remove(old.c_str());
        const bool hadOld = is_dir(target) ? false : std::rename(target.c_str(), old.c_str()) == 0;   // the old file is kept as <name>.old
        if (std::rename(fresh.c_str(), target.c_str()) != 0)
        {
            if (hadOld) { std::rename(old.c_str(), target.c_str()); }        // put the old one back: never leave the file missing
            std::remove(fresh.c_str());
            error = "could not put the new file in place";
            return false;
        }
        return true;
    }

    void set_mount_guard(std::function<bool(unsigned long long titleId)> guard)
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        g_mountGuard = std::move(guard);
    }

    void set_preferred_user(const std::string &hex)
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        if (hex == g_preferredUser) { return; }
        g_preferredUser = hex;
        if (!g_mountedKey.empty()) { fsdevUnmountDevice(SAVE_DEVICE); g_mountedKey.clear(); }   // the next use mounts the chosen profile's save
    }

    std::vector<NxUser> list_users()
    {
        std::vector<NxUser> out;
        if (g_scopeBegin) { g_scopeBegin(); }
        Result rc = accountInitialize(AccountServiceType_Application);
        if (R_FAILED(rc)) { rc = accountInitialize(AccountServiceType_System); }
        if (R_SUCCEEDED(rc))
        {
            AccountUid users[ACC_USER_LIST_SIZE]{};
            s32 total = 0;
            if (R_SUCCEEDED(accountListAllUsers(users, ACC_USER_LIST_SIZE, &total)))
            {
                for (s32 i = 0; i < total; ++i)
                {
                    NxUser user;
                    char idText[40];
                    std::snprintf(idText, sizeof(idText), "%016llx%016llx", static_cast<unsigned long long>(users[i].uid[0]), static_cast<unsigned long long>(users[i].uid[1]));
                    user.id   = idText;
                    user.name = "Profile " + std::to_string(i + 1);
                    AccountProfile profile;
                    if (R_SUCCEEDED(accountGetProfile(&profile, users[i])))
                    {
                        AccountProfileBase base{};
                        if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base)) && base.nickname[0]) { user.name = std::string(base.nickname, strnlen(base.nickname, sizeof(base.nickname))); }
                        accountProfileClose(&profile);
                    }
                    out.push_back(user);
                }
            }
            accountExit();
        }
        if (g_scopeEnd) { g_scopeEnd(); }
        return out;
    }

    void shutdown_save_data()
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        if (!g_mountedKey.empty()) { fsdevCommitDevice(SAVE_DEVICE); fsdevUnmountDevice(SAVE_DEVICE); g_mountedKey.clear(); }
    }
} // namespace gssnx
