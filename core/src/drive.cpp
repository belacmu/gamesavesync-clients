#include "gss/drive.hpp"

#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cstdlib>

namespace gss
{
    namespace
    {
        constexpr const char *API        = "https://www.googleapis.com/drive/v3/files";
        constexpr const char *UPLOAD     = "https://www.googleapis.com/upload/drive/v3/files";
        constexpr const char *TOKEN_URL  = "https://oauth2.googleapis.com/token";
        constexpr const char *DEVICE_URL = "https://oauth2.googleapis.com/device/code";
        constexpr const char *SCOPE      = "https://www.googleapis.com/auth/drive.file";
        constexpr const char *FOLDER     = "application/vnd.google-apps.folder";
        constexpr const char *SECRET_KEY = "drive.refresh_token";

        HttpRequest form_post(const std::string &url, const std::vector<std::pair<std::string, std::string>> &fields)
        {
            HttpRequest request;
            request.method  = "POST";
            request.url     = url;
            request.headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
            request.body    = form_encode(fields);
            return request;
        }

        std::string api_error(const HttpResponse &response)
        {
            Json json;
            if (Json::parse(response.body, json))
            {
                const std::string message = json.get("error").get("message").str();
                if (!message.empty()) { return "Google Drive said: " + message; }
                const std::string code = json.get("error").str();
                if (!code.empty()) { return "Google said: " + code + " " + json.get("error_description").str(); }
            }
            if (response.status == 0) { return "network error: " + response.error; }
            return "Google Drive returned HTTP " + std::to_string(response.status);
        }
    } // namespace

    DriveCloud::DriveCloud(Http &http, SecretStore &secrets, Clock &clock, DriveConfig config, DriveShared *shared)
        : m_http(http),
          m_secrets(secrets),
          m_clock(clock),
          m_config(std::move(config)),
          m_shared(shared)
    {
        if (m_shared)
        {
            std::lock_guard<std::mutex> guard(m_shared->lock);
            m_accessToken   = m_shared->token;
            m_accessExpires = m_shared->expires;
            m_dirIds        = m_shared->dirIds;
            m_seeded        = !m_dirIds.empty();
        }
    }

    void DriveCloud::publish_ids()
    {
        if (!m_shared) { return; }
        std::lock_guard<std::mutex> guard(m_shared->lock);
        m_shared->dirIds = m_dirIds;
    }

    void DriveCloud::drop_shared_ids()
    {
        m_dirIds.clear();
        m_children.clear();
        m_seeded = false;
        if (!m_shared) { return; }
        std::lock_guard<std::mutex> guard(m_shared->lock);
        m_shared->dirIds.clear();
    }

    bool DriveCloud::fail(const std::string &message)
    {
        m_lastError = message;
        return false;
    }

    // ---- sign-in ---------------------------------------------------------------------------------------------

    bool DriveCloud::signed_in()
    {
        std::string token;
        return m_secrets.get(SECRET_KEY, token) && !token.empty();
    }

    void DriveCloud::sign_out()
    {
        m_secrets.erase(SECRET_KEY);
        m_accessToken.clear();
        m_children.clear();
        m_dirIds.clear();
    }

    bool DriveCloud::begin_sign_in(DeviceCode &out, std::string &error)
    {
        const HttpResponse response = m_http.perform(form_post(DEVICE_URL, {{"client_id", m_config.client_id}, {"scope", SCOPE}}));
        Json json;
        if (response.status != 200 || !Json::parse(response.body, json) || json.get("device_code").str().empty())
        {
            error = api_error(response);
            return false;
        }
        out.device_code = json.get("device_code").str();
        out.user_code   = json.get("user_code").str();
        out.url         = json.get("verification_url").str();
        out.expires_in  = static_cast<int>(json.get("expires_in").num(1800));
        out.interval    = static_cast<int>(json.get("interval").num(5));
        return true;
    }

    SignInStatus DriveCloud::poll_sign_in(const DeviceCode &code, std::string &error)
    {
        const HttpResponse response = m_http.perform(form_post(TOKEN_URL, {{"client_id", m_config.client_id},
                                                                          {"client_secret", m_config.client_secret},
                                                                          {"device_code", code.device_code},
                                                                          {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}}));
        Json json;
        if (!Json::parse(response.body, json)) { error = api_error(response); return SignInStatus::Error; }
        const std::string problem = json.get("error").str();
        if (problem == "authorization_pending") { return SignInStatus::Waiting; }
        if (problem == "slow_down") { return SignInStatus::SlowDown; }
        if (problem == "expired_token") { return SignInStatus::Expired; }
        if (problem == "access_denied") { return SignInStatus::Denied; }
        if (!problem.empty()) { error = api_error(response); return SignInStatus::Error; }

        const std::string refresh = json.get("refresh_token").str();
        if (refresh.empty() || json.get("access_token").str().empty()) { error = "Google's reply had no refresh token"; return SignInStatus::Error; }
        m_secrets.set(SECRET_KEY, refresh);
        m_accessToken   = json.get("access_token").str();
        m_accessExpires = m_clock.now() + json.get("expires_in").num(3600) - 60;
        m_needsSignIn   = false;
        return SignInStatus::Done;
    }

    bool DriveCloud::refresh_access_token(std::string &error)
    {
        std::string refresh;
        if (!m_secrets.get(SECRET_KEY, refresh) || refresh.empty())
        {
            m_needsSignIn = true;
            error         = "not signed in to Google Drive";
            return false;
        }
        const HttpResponse response = m_http.perform(form_post(TOKEN_URL, {{"client_id", m_config.client_id},
                                                                          {"client_secret", m_config.client_secret},
                                                                          {"refresh_token", refresh},
                                                                          {"grant_type", "refresh_token"}}));
        Json json;
        if (!Json::parse(response.body, json)) { error = api_error(response); return false; }
        if (json.get("error").str() == "invalid_grant")
        {
            m_needsSignIn = true;   // revoked, or the weekly expiry while the Google app is in Testing mode
            error         = "Google Drive sign-in expired. Sign in again.";
            return false;
        }
        if (json.get("access_token").str().empty()) { error = api_error(response); return false; }
        m_accessToken   = json.get("access_token").str();
        m_accessExpires = m_clock.now() + json.get("expires_in").num(3600) - 60;
        if (m_shared)
        {
            std::lock_guard<std::mutex> guard(m_shared->lock);
            m_shared->token   = m_accessToken;
            m_shared->expires = m_accessExpires;
        }
        return true;
    }

    bool DriveCloud::authorize(std::string &error)
    {
        if (!m_accessToken.empty() && m_clock.now() < m_accessExpires) { return true; }
        return refresh_access_token(error);
    }

    // ---- requests: auth, one refresh on 401, back-off on rate limits and server trouble ------------------------

    bool DriveCloud::send(HttpRequest request, HttpResponse &response)
    {
        bool refreshed = false;
        double wait    = 1;
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            std::string error;
            if (!authorize(error)) { return fail(error); }
            // The request is signed in place (never copied: a chunk of an upload is a quarter of a megabyte, and a Switch job has 2 MiB in all).
            request.headers.erase(std::remove_if(request.headers.begin(), request.headers.end(), [](const std::pair<std::string, std::string> &h) { return h.first == "Authorization"; }), request.headers.end());
            request.headers.push_back({"Authorization", "Bearer " + m_accessToken});
            response = m_http.perform(request);

            if (response.status == 401 && !refreshed)
            {
                refreshed = true;
                m_accessToken.clear();
                continue;
            }
            const bool rateLimited = response.status == 429 || (response.status == 403 && response.body.find("ateLimitExceeded") != std::string::npos);
            if (rateLimited || response.status >= 500 || response.status == 0)
            {
                m_clock.sleep(wait);
                wait *= 2;
                continue;
            }
            return true;
        }
        return fail(api_error(response));
    }

    // ---- folder and file lookup ------------------------------------------------------------------------------

    bool DriveCloud::children(const std::string &parentId, std::vector<Item> *&out)
    {
        auto cached = m_children.find(parentId);
        if (cached != m_children.end()) { out = &cached->second; return true; }

        std::vector<Item> items;
        std::string pageToken;
        do
        {
            std::string url = std::string(API) + "?q=" + url_encode("'" + parentId + "' in parents and trashed=false") +
                              "&fields=" + url_encode("nextPageToken,files(id,name,mimeType,size,modifiedTime)") + "&orderBy=createdTime&pageSize=1000";
            if (!pageToken.empty()) { url += "&pageToken=" + url_encode(pageToken); }
            HttpRequest request;
            request.url = url;
            HttpResponse response;
            if (!send(request, response)) { return false; }
            Json json;
            if (response.status != 200 || !Json::parse(response.body, json)) { return fail(api_error(response)); }
            for (const Json &file : json.get("files").items()) { items.push_back({file.get("id").str(), file.get("name").str(), file.get("mimeType").str() == FOLDER, std::strtoull(file.get("size").str().c_str(), nullptr, 10), carryover::parse_time(file.get("modifiedTime").str())}); }
            pageToken = json.get("nextPageToken").str();
        } while (!pageToken.empty());

        m_children[parentId] = std::move(items);
        out                  = &m_children[parentId];
        return true;
    }

    // Oldest match wins (listing is ordered by creation time), so duplicates never make two devices disagree.
    bool DriveCloud::find_child(const std::string &parentId, const std::string &name, bool wantDir, Item &found, bool &exists)
    {
        std::vector<Item> *items = nullptr;
        if (!children(parentId, items)) { return false; }
        exists = false;
        for (const Item &item : *items)
        {
            if (item.name == name && item.is_dir == wantDir) { found = item; exists = true; break; }
        }
        return true;
    }

    bool DriveCloud::create_folder(const std::string &parentId, const std::string &name, std::string &idOut)
    {
        Json body = Json::object();
        Json parents = Json::array();
        parents.push(parentId);
        body.set("name", name).set("mimeType", FOLDER).set("parents", parents);
        HttpRequest request;
        request.method  = "POST";
        request.url     = std::string(API) + "?fields=id";
        request.headers = {{"Content-Type", "application/json; charset=UTF-8"}};
        request.body    = body.dump();
        HttpResponse response;
        if (!send(request, response)) { return false; }
        Json json;
        if (response.status != 200 || !Json::parse(response.body, json) || json.get("id").str().empty()) { return fail(api_error(response)); }
        idOut = json.get("id").str();
        std::vector<Item> *items = nullptr;
        if (children(parentId, items)) { items->push_back({idOut, name, true}); }
        m_children[idOut] = {};   // a folder we just made is empty: no need to ask Drive
        return true;
    }

    std::vector<std::string> DriveCloud::root_parts() const
    {
        std::vector<std::string> parts;
        for (const std::string &part : split(m_config.root_name, '/'))
        {
            if (!part.empty()) { parts.push_back(part); }
        }
        return parts;
    }

    bool DriveCloud::resolve_dir(const std::vector<std::string> &parts, bool create, std::string &idOut, bool &exists)
    {
        std::string current = m_config.root_folder_id.empty() ? "root" : m_config.root_folder_id;
        std::string path;
        std::vector<std::string> full = root_parts();
        full.insert(full.end(), parts.begin(), parts.end());
        exists = true;
        for (const std::string &part : full)
        {
            path += "/" + part;
            auto known = m_dirIds.find(path);
            if (known != m_dirIds.end()) { current = known->second; continue; }
            Item found;
            bool present = false;
            if (!find_child(current, part, true, found, present)) { return false; }
            if (!present)
            {
                if (!create) { exists = false; return true; }
                std::string created;
                if (!create_folder(current, part, created)) { return false; }
                current = created;
            }
            else { current = found.id; }
            m_dirIds[path] = current;
        }
        idOut = current;
        publish_ids();
        return true;
    }

    // ---- Cloud interface -------------------------------------------------------------------------------------

    Result DriveCloud::list_once(const std::string &dir, std::vector<CloudEntry> &out)
    {
        out.clear();
        std::string id;
        bool exists = false;
        const std::vector<std::string> parts = dir.empty() ? std::vector<std::string>{} : split(dir, '/');
        if (!resolve_dir(parts, false, id, exists)) { return Result::Error; }
        if (!exists) { return Result::NotFound; }
        std::vector<Item> *items = nullptr;
        if (!children(id, items)) { return Result::Error; }
        for (const Item &item : *items) { out.push_back({item.name, item.is_dir, item.size, item.mtime}); }
        return Result::Ok;
    }

    Result DriveCloud::read_once(const std::string &path, std::string &out)
    {
        std::vector<std::string> parts = split(path, '/');
        const std::string name         = parts.back();
        parts.pop_back();
        std::string dirId;
        bool exists = false;
        if (!resolve_dir(parts, false, dirId, exists)) { return Result::Error; }
        if (!exists) { return Result::NotFound; }
        Item file;
        if (!find_child(dirId, name, false, file, exists)) { return Result::Error; }
        if (!exists) { return Result::NotFound; }

        HttpRequest request;
        request.url = std::string(API) + "/" + file.id + "?alt=media";
        HttpResponse response;
        if (!send(request, response)) { return Result::Error; }
        if (response.status == 404) { forget(dirId, file.id); return Result::NotFound; }
        if (response.status != 200) { fail(api_error(response)); return Result::Error; }
        out = std::move(response.body);
        return Result::Ok;
    }

    bool DriveCloud::write_once(const std::string &path, const std::string &data)
    {
        std::vector<std::string> parts = split(path, '/');
        const std::string name         = parts.back();
        parts.pop_back();
        std::string dirId;
        bool exists = false;
        if (!resolve_dir(parts, true, dirId, exists)) { return false; }
        Item file;
        if (!find_child(dirId, name, false, file, exists)) { return false; }

        HttpRequest request;
        HttpResponse response;
        if (exists)
        {
            request.method  = "PATCH";
            request.url     = std::string(UPLOAD) + "/" + file.id + "?uploadType=media&fields=id";
            request.headers = {{"Content-Type", "application/octet-stream"}};
            request.body    = data;
            if (!send(request, response)) { return false; }
            if (response.status != 200) { return fail(api_error(response)); }
            return true;
        }

        Json metadata = Json::object();
        Json parents  = Json::array();
        parents.push(dirId);
        metadata.set("name", name).set("parents", parents);
        const std::string boundary = "gss-boundary-7f3a9c2e41";
        request.method  = "POST";
        request.url     = std::string(UPLOAD) + "?uploadType=multipart&fields=id";
        request.headers = {{"Content-Type", "multipart/related; boundary=" + boundary}};
        request.body    = "--" + boundary + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" + metadata.dump() + "\r\n--" + boundary +
                          "\r\nContent-Type: application/octet-stream\r\n\r\n" + data + "\r\n--" + boundary + "--";
        if (!send(request, response)) { return false; }
        Json json;
        if (response.status != 200 || !Json::parse(response.body, json) || json.get("id").str().empty()) { return fail(api_error(response)); }
        std::vector<Item> *items = nullptr;
        if (children(dirId, items)) { items->push_back({json.get("id").str(), name, false}); }
        return true;
    }

    // ---- streaming: ranges for downloads, resumable sessions for uploads -------------------------------------------------

    namespace
    {
        constexpr size_t DRIVE_CHUNK = 256 * 1024;   // Drive wants upload chunks in multiples of this, except the last
        constexpr size_t RANGE_CHUNK = 128 * 1024;   // a download range can be any size: smaller, because a Switch job has 2 MiB in all

        std::string header_value(const HttpResponse &response, const std::string &wanted)
        {
            for (const auto &[name, value] : response.headers)
            {
                if (name.size() != wanted.size()) { continue; }
                bool same = true;
                for (size_t i = 0; i < name.size(); ++i) { if (std::tolower(static_cast<unsigned char>(name[i])) != std::tolower(static_cast<unsigned char>(wanted[i]))) { same = false; break; } }
                if (same) { return value; }
            }
            return {};
        }
    } // namespace

    /// A file read in ranges. The first range is fetched when it is opened, which tells how big the file is.
    class DriveReader : public FileReader
    {
        public:
            DriveReader(DriveCloud &drive, std::string id) : m_drive(drive), m_id(std::move(id)) {}

            /// The first fetch. NotFound if the file is gone; Error if it cannot be read.
            Result open()
            {
                const int status = fetch(0);
                if (status == 404) { return Result::NotFound; }
                return status == 0 ? Result::Ok : Result::Error;
            }
            uint64_t size() const override { return m_total; }
            size_t read(char *buffer, size_t size) override
            {
                size_t served = 0;
                while (served < size)
                {
                    if (m_pos < m_chunk.size())
                    {
                        const size_t take = std::min(size - served, m_chunk.size() - m_pos);
                        std::copy(m_chunk.data() + m_pos, m_chunk.data() + m_pos + take, buffer + served);
                        m_pos += take;
                        served += take;
                        continue;
                    }
                    if (m_failed || m_offset >= m_total) { break; }
                    if (fetch(m_offset) != 0) { m_failed = true; break; }
                }
                return served;
            }

        private:
            /// 0 on success, else the HTTP status (or -1 for any other failure).
            int fetch(uint64_t offset)
            {
                HttpRequest request;
                request.url = std::string(API) + "/" + m_id + "?alt=media";
                request.headers = {{"Range", "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + RANGE_CHUNK - 1)}};
                HttpResponse response;
                if (!m_drive.send(request, response)) { return -1; }
                if (response.status == 416 && offset == 0) { m_total = 0; m_chunk.clear(); m_pos = 0; return 0; }   // an empty file has no ranges
                if (response.status == 206)
                {
                    // Content-Range: bytes a-b/total
                    const std::string range = header_value(response, "Content-Range");
                    const size_t slash = range.find('/');
                    if (slash == std::string::npos) { return -1; }
                    m_total = std::strtoull(range.c_str() + slash + 1, nullptr, 10);
                    if (response.body.empty()) { return -1; }
                }
                else if (response.status == 200 && offset == 0) { m_total = response.body.size(); }   // a server that ignored the range sent it all
                else { m_drive.fail(api_error(response)); return response.status == 404 ? 404 : -1; }
                m_offset = offset + response.body.size();
                m_chunk = std::move(response.body);
                m_pos = 0;
                return 0;
            }

            DriveCloud &m_drive;
            std::string m_id;
            std::string m_chunk;
            size_t m_pos{0};
            uint64_t m_total{0}, m_offset{0};
            bool m_failed{false};
    };

    /// A file written in pieces. Up to one chunk is kept; more than that starts a resumable upload, which only becomes the file when its last chunk arrives.
    class DriveWriter : public FileWriter
    {
        public:
            DriveWriter(DriveCloud &drive, std::string path) : m_drive(drive), m_path(std::move(path)) {}
            ~DriveWriter() override { abort(); }

            bool write(const char *data, size_t size) override
            {
                if (m_done || m_failed) { return false; }
                m_buffer.append(data, size);
                while (m_buffer.size() > DRIVE_CHUNK)
                {
                    if (!m_session.empty() || start_session()) { if (send_chunk(DRIVE_CHUNK, false)) { continue; } }
                    m_failed = true;
                    return false;
                }
                return true;
            }

            bool commit() override
            {
                if (m_done || m_failed) { return false; }
                m_done = true;
                if (m_session.empty()) { return m_drive.write(m_path, m_buffer); }   // small: one request, as write() does
                if (!send_chunk(m_buffer.size(), true)) { m_failed = true; cancel(); return false; }
                return true;
            }

            void abort() override
            {
                if (m_done && m_session.empty()) { return; }
                m_done = true;
                m_buffer.clear();
                cancel();
            }

        private:
            void cancel()
            {
                if (m_session.empty()) { return; }
                HttpRequest request;
                request.method = "DELETE";
                request.url = m_session;
                HttpResponse response;
                m_drive.send(request, response);   // best effort: an upload that is never finished expires on its own
                m_session.clear();
            }

            bool start_session()
            {
                std::vector<std::string> parts = split(m_path, '/');
                const std::string name = parts.back();
                parts.pop_back();
                std::string dirId;
                bool exists = false;
                if (!m_drive.resolve_dir(parts, true, dirId, exists)) { return false; }
                DriveCloud::Item file;
                if (!m_drive.find_child(dirId, name, false, file, exists)) { return false; }
                m_dirId = dirId;
                m_name = name;
                m_existing = exists;

                HttpRequest request;
                request.headers = {{"Content-Type", "application/json; charset=UTF-8"}, {"X-Upload-Content-Type", "application/octet-stream"}};
                if (exists)
                {
                    request.method = "PATCH";
                    request.url = std::string(UPLOAD) + "/" + file.id + "?uploadType=resumable&fields=id";
                    request.body = "{}";
                }
                else
                {
                    Json metadata = Json::object();
                    Json parents = Json::array();
                    parents.push(dirId);
                    metadata.set("name", name).set("parents", parents);
                    request.method = "POST";
                    request.url = std::string(UPLOAD) + "?uploadType=resumable&fields=id";
                    request.body = metadata.dump();
                }
                HttpResponse response;
                if (!m_drive.send(request, response)) { return false; }
                const std::string location = header_value(response, "Location");
                if (response.status != 200 || location.empty()) { return m_drive.fail(api_error(response)); }
                m_session = location;
                return true;
            }

            /// Sends the first `size` bytes of the buffer as the next chunk; with `last`, the buffer's whole content, and the total is now known.
            bool send_chunk(size_t size, bool last)
            {
                size_t from = 0;   // how much of this chunk the server already has (after a lost answer)
                for (int attempt = 0; attempt < 4; ++attempt)
                {
                    const uint64_t start = m_sent + from, end = m_sent + size;   // bytes start .. end-1
                    HttpRequest request;
                    request.method = "PUT";
                    request.url = m_session;
                    request.headers = {{"Content-Type", "application/octet-stream"},
                                       {"Content-Range", "bytes " + std::to_string(start) + "-" + std::to_string(end - 1) + "/" + (last ? std::to_string(end) : std::string("*"))}};
                    request.body.assign(m_buffer, from, size - from);   // the one copy of the chunk
                    HttpResponse response;
                    if (!m_drive.send(std::move(request), response)) { return false; }
                    if (last && (response.status == 200 || response.status == 201))
                    {
                        Json json;
                        if (!Json::parse(response.body, json) || json.get("id").str().empty()) { return m_drive.fail(api_error(response)); }
                        if (!m_existing)
                        {
                            std::vector<DriveCloud::Item> *items = nullptr;
                            if (m_drive.children(m_dirId, items)) { items->push_back({json.get("id").str(), m_name, false}); }
                        }
                        m_session.clear();
                        return true;
                    }
                    if (response.status != 308) { return m_drive.fail(api_error(response)); }
                    // "Resume incomplete": Range says how much the server has.
                    const std::string range = header_value(response, "Range");   // bytes=0-N
                    const size_t dash = range.find('-');
                    const uint64_t have = dash == std::string::npos ? 0 : std::strtoull(range.c_str() + dash + 1, nullptr, 10) + 1;
                    if (have >= end && !last)
                    {
                        m_sent = end;
                        m_buffer.erase(0, size);
                        return true;
                    }
                    if (have < m_sent || have > end) { return m_drive.fail("the upload got out of step with Drive"); }
                    from = static_cast<size_t>(have - m_sent);   // send the rest of this chunk again
                }
                return m_drive.fail("Drive did not take the upload");
            }

            DriveCloud &m_drive;
            std::string m_path, m_dirId, m_name, m_session, m_buffer;
            bool m_existing{false}, m_done{false}, m_failed{false};
            uint64_t m_sent{0};
    };

    Result DriveCloud::open_read(const std::string &path, std::unique_ptr<FileReader> &out)
    {
        out.reset();
        std::vector<std::string> parts = split(path, '/');
        const std::string name = parts.back();
        parts.pop_back();
        std::string dirId;
        bool exists = false;
        if (!resolve_dir(parts, false, dirId, exists)) { return Result::Error; }
        if (!exists) { return Result::NotFound; }
        Item file;
        if (!find_child(dirId, name, false, file, exists)) { return Result::Error; }
        if (!exists) { return Result::NotFound; }
        auto reader = std::make_unique<DriveReader>(*this, file.id);
        const Result opened = reader->open();
        if (opened == Result::NotFound) { forget(dirId, file.id); return Result::NotFound; }
        if (opened != Result::Ok) { return Result::Error; }
        out = std::move(reader);
        return Result::Ok;
    }

    std::unique_ptr<FileWriter> DriveCloud::begin_write(const std::string &path) { return std::make_unique<DriveWriter>(*this, path); }

    void DriveCloud::forget(const std::string &parentId, const std::string &id)
    {
        auto listing = m_children.find(parentId);
        if (listing != m_children.end())
        {
            auto &items = listing->second;
            items.erase(std::remove_if(items.begin(), items.end(), [&](const Item &item) { return item.id == id; }), items.end());
        }
        m_children.erase(id);
        for (auto it = m_dirIds.begin(); it != m_dirIds.end();)
        {
            if (it->second == id) { it = m_dirIds.erase(it); } else { ++it; }
        }
    }

    bool DriveCloud::remove_once(const std::string &path)
    {
        std::vector<std::string> parts = split(path, '/');
        const std::string name         = parts.back();
        parts.pop_back();
        std::string dirId;
        bool exists = false;
        if (!resolve_dir(parts, false, dirId, exists)) { return false; }
        if (!exists) { return true; }

        // The name may be a file or a folder; trash whichever exists.
        for (const bool wantDir : {false, true})
        {
            Item item;
            if (!find_child(dirId, name, wantDir, item, exists)) { return false; }
            while (exists)
            {
                HttpRequest request;
                request.method  = "PATCH";
                request.url     = std::string(API) + "/" + item.id + "?fields=id";
                request.headers = {{"Content-Type", "application/json; charset=UTF-8"}};
                request.body    = "{\"trashed\":true}";
                HttpResponse response;
                if (!send(request, response)) { return false; }
                if (response.status != 200 && response.status != 404) { return fail(api_error(response)); }
                forget(dirId, item.id);
                if (!find_child(dirId, name, wantDir, item, exists)) { return false; }   // duplicates: trash them all
            }
        }
        return true;
    }

    bool DriveCloud::changes_since(std::string &token, std::vector<std::string> &games)
    {
        games.clear();
        if (token.empty())
        {
            HttpRequest request;
            request.url = "https://www.googleapis.com/drive/v3/changes/startPageToken";
            HttpResponse response;
            if (!send(request, response)) { return false; }
            Json json;
            if (response.status != 200 || !Json::parse(response.body, json) || json.get("startPageToken").str().empty()) { return fail(api_error(response)); }
            token = json.get("startPageToken").str();
            return true;
        }
        // Game folders this device already knows: <root>/<game> (our own layout), and <root>/games/<key> (Carryover's), where the key is the cloud folder's name.
        std::map<std::string, std::string> gameOf;   // folder id -> game (or key)
        std::string prefix;                          // "/Games/Carryover/": what every path below the root starts with
        for (const std::string &part : root_parts()) { prefix += "/" + part; }
        prefix += "/";
        for (const auto &[path, id] : m_dirIds)
        {
            if (path.compare(0, prefix.size(), prefix) != 0) { continue; }
            const std::vector<std::string> parts = split(path.substr(prefix.size()), '/');
            if (parts.size() == 1) { gameOf[id] = parts[0]; }
            else if (parts.size() == 2 && parts[0] == "games") { gameOf[id] = parts[1]; }
        }
        if (gameOf.empty()) { return false; }
        std::string page = token;
        for (int guard = 0; guard < 50; ++guard)
        {
            HttpRequest request;
            request.url = "https://www.googleapis.com/drive/v3/changes?pageSize=1000&pageToken=" + url_encode(page) +
                          "&fields=" + url_encode("nextPageToken,newStartPageToken,changes(removed,file(name,parents))");
            HttpResponse response;
            if (!send(request, response)) { return false; }
            Json json;
            if (response.status != 200 || !Json::parse(response.body, json)) { token.clear(); return fail(api_error(response)); }
            for (const Json &change : json.get("changes").items())
            {
                if (change.get("removed").boolean(false) || change.get("file").is_null())
                {
                    for (const auto &[id, game] : gameOf) { games.push_back(game); }   // cannot tell which: look at everything
                    continue;
                }
                const Json &file = change.get("file");
                // The file that says "a newer save is up": our pointer, or Carryover's manifest.
                if (file.get("name").str() != "latest.json" && file.get("name").str() != "manifest.json") { continue; }
                for (const Json &parent : file.get("parents").items())
                {
                    auto found = gameOf.find(parent.str());
                    if (found != gameOf.end()) { games.push_back(found->second); }
                }
            }
            if (!json.get("nextPageToken").str().empty()) { page = json.get("nextPageToken").str(); continue; }
            if (!json.get("newStartPageToken").str().empty()) { token = json.get("newStartPageToken").str(); }
            std::sort(games.begin(), games.end());
            games.erase(std::unique(games.begin(), games.end()), games.end());
            return true;
        }
        token.clear();
        return fail("too many changes to follow");
    }

    // A cached folder id can go stale (the folder was deleted or replaced elsewhere). If a call using cached ids fails,
    // forget them and try once more from scratch.
    Result DriveCloud::list(const std::string &dir, std::vector<CloudEntry> &out)
    {
        Result r = list_once(dir, out);
        if (r == Result::Error && m_seeded) { drop_shared_ids(); r = list_once(dir, out); }
        return r;
    }

    Result DriveCloud::read(const std::string &path, std::string &out)
    {
        Result r = read_once(path, out);
        if (r == Result::Error && m_seeded) { drop_shared_ids(); r = read_once(path, out); }
        return r;
    }

    bool DriveCloud::write(const std::string &path, const std::string &data)
    {
        bool ok = write_once(path, data);
        if (!ok && m_seeded) { drop_shared_ids(); ok = write_once(path, data); }
        return ok;
    }

    bool DriveCloud::remove(const std::string &path)
    {
        bool ok = remove_once(path);
        if (!ok && m_seeded) { drop_shared_ids(); ok = remove_once(path); }
        return ok;
    }
} // namespace gss
