#include "gssui/app.hpp"

#include "gss/json.hpp"
#include "gss/rclone.hpp"

namespace gssui
{
    DriveService::DriveService(gss::Http &http, gss::SecretStore &secrets, gss::Clock &clock, gss::FileAccess &files, std::vector<std::string> clientFiles, std::vector<std::string> rcloneFiles)
        : m_http(http),
          m_secrets(secrets),
          m_clock(clock),
          m_files(files),
          m_clientFiles(std::move(clientFiles)),
          m_rcloneFiles(std::move(rcloneFiles))
    {
    }

    static void split_path(const std::string &path, std::string &dir, std::string &name)
    {
        const size_t slash = path.find_last_of('/');
        dir                = slash == std::string::npos ? "." : path.substr(0, slash);
        name               = slash == std::string::npos ? path : path.substr(slash + 1);
    }

    std::string DriveService::client_file_path() const
    {
        for (const std::string &path : m_clientFiles)
        {
            std::string dir, name, data;
            split_path(path, dir, name);
            if (m_files.read(dir, name, data)) { return path; }
        }
        return {};
    }

    bool DriveService::read_first(const std::vector<std::string> &paths, std::string &data, std::string &dir) const
    {
        for (const std::string &path : paths)
        {
            std::string name;
            split_path(path, dir, name);
            if (m_files.read(dir, name, data)) { return true; }
        }
        return false;
    }

    // Carryover's login: its rclone.conf (and the settings.json beside it, which names the remote and the folder). The file is the sign-in; nothing is asked on the device.
    bool DriveService::load_rclone(gss::DriveConfig &config, std::string &why)
    {
        std::string text, dir;
        if (!read_first(m_rcloneFiles, text, dir)) { return false; }
        std::vector<gss::RcloneRemote> remotes;
        if (!gss::parse_rclone_conf(text, remotes, why)) { return false; }

        gss::CarryoverSettings settings;
        std::string settingsText;
        if (m_files.read(dir, "settings.json", settingsText)) { gss::parse_carryover_settings(settingsText, settings); }

        m_sharedBackups = settings.backup_retention;
        const gss::RcloneRemote *remote = gss::choose_remote(remotes, settings.remote);
        if (!remote) { return false; }
        if (!remote->unusable.empty()) { why = remote->unusable; return false; }

        config.client_id      = remote->client_id;
        config.client_secret  = remote->client_secret;
        config.root_folder_id = remote->root_folder_id;
        if (m_carryoverFolder) { config.root_name = gss::clean_root(settings.root); }

        // The file's token becomes this device's sign-in when it is new to this device. After "sign out" it is not taken again, until the file holds a different token
        // (a newer copy of rclone.conf).
        std::string current, imported, signedOut;
        m_secrets.get("drive.refresh_token", current);
        m_secrets.get("drive.rclone_token", imported);
        m_secrets.get("drive.rclone_off", signedOut);
        if (signedOut != remote->refresh_token && (imported != remote->refresh_token || current != remote->refresh_token))
        {
            m_secrets.set("drive.refresh_token", remote->refresh_token);
            m_secrets.set("drive.rclone_token", remote->refresh_token);
        }
        std::lock_guard<std::mutex> guard(m_loginLock);
        m_borrowed    = true;
        m_loginSource = "Carryover's Google login (" + remote->name + ")";
        return true;
    }

    bool DriveService::load_config(gss::DriveConfig &config, std::string &problem)
    {
        std::string why;
        if (load_rclone(config, why)) { std::lock_guard<std::mutex> guard(m_loginLock); m_loginNote.clear(); return true; }
        {
            std::lock_guard<std::mutex> guard(m_loginLock);
            m_borrowed = false;
            m_loginNote = why;
            m_loginSource.clear();
        }

        const std::string path = client_file_path();
        if (path.empty())
        {
            if (!why.empty()) { problem = why; return false; }
            problem = "One-time setup: copy your google_client.json (or Carryover's rclone.conf) to " + (m_clientFiles.empty() ? std::string("the app's folder") : m_clientFiles.front().substr(0, m_clientFiles.front().find_last_of('/'))) + ", then try again.";
            return false;
        }
        std::string dir, name, data;
        split_path(path, dir, name);
        m_files.read(dir, name, data);
        gss::Json json;
        if (!gss::Json::parse(data, json) || json.get("installed").get("client_id").str().empty())
        {
            problem = "The Google client file at " + path + " could not be read.";
            return false;
        }
        config.client_id     = json.get("installed").get("client_id").str();
        config.client_secret = json.get("installed").get("client_secret").str();
        {
            std::lock_guard<std::mutex> guard(m_loginLock);
            m_loginSource = "this app's own Google login";
        }

        // An earlier test app saved its sign-in inside this file; reuse it so nobody has to sign in twice.
        std::string existing;
        if (!m_secrets.get("drive.refresh_token", existing) || existing.empty())
        {
            const std::string refresh = json.get("installed").get("refresh_token").str();
            if (!refresh.empty()) { m_secrets.set("drive.refresh_token", refresh); }
        }
        return true;
    }

    int DriveService::shared_backup_retention()
    {
        gss::DriveConfig config;
        std::string problem;
        load_config(config, problem);   // reads Carryover's settings.json beside the login, if there is one
        return m_sharedBackups;
    }

    std::string DriveService::login_source()
    {
        gss::DriveConfig config;
        std::string problem;
        load_config(config, problem);
        std::lock_guard<std::mutex> guard(m_loginLock);
        return m_loginSource;
    }

    bool DriveService::sees_all_files()
    {
        gss::DriveConfig config;
        std::string problem;
        if (!load_config(config, problem)) { return true; }   // nothing to judge yet
        std::lock_guard<std::mutex> guard(m_loginLock);
        return m_borrowed;                                     // our own login is scoped to what this app made
    }

    std::string DriveService::login_note()
    {
        gss::DriveConfig config;
        std::string problem;
        load_config(config, problem);
        std::lock_guard<std::mutex> guard(m_loginLock);
        return m_loginNote;
    }

    bool DriveService::ready(std::string &problem)
    {
        gss::DriveConfig config;
        return load_config(config, problem);
    }

    bool DriveService::signed_in()
    {
        gss::DriveConfig config;
        std::string problem;
        if (!load_config(config, problem)) { return false; }
        std::string token;
        return m_secrets.get("drive.refresh_token", token) && !token.empty();
    }

    std::unique_ptr<gss::Cloud> DriveService::open(std::string &problem)
    {
        gss::DriveConfig config;
        if (!load_config(config, problem)) { return nullptr; }
        return std::make_unique<gss::DriveCloud>(m_http, m_secrets, m_clock, config, &m_shared);
    }

    bool DriveService::changes(std::string &token, std::vector<std::string> &games, std::string &problem)
    {
        auto cloud = open(problem);
        if (!cloud) { return false; }
        gss::DriveCloud &drive = static_cast<gss::DriveCloud &>(*cloud);
        if (drive.changes_since(token, games)) { return true; }
        problem = drive.last_error();
        return false;
    }

    bool DriveService::begin_sign_in(gss::DeviceCode &code, std::string &error)
    {
        gss::DriveConfig config;
        if (!load_config(config, error)) { return false; }
        {
            std::lock_guard<std::mutex> guard(m_loginLock);
            if (m_borrowed)
            {
                error = "This app uses Carryover's Google login. To sign in again, sign in to Google Drive in Carryover, then copy its rclone.conf to this device again.";
                return false;
            }
        }
        m_signIn = std::make_unique<gss::DriveCloud>(m_http, m_secrets, m_clock, config);
        return m_signIn->begin_sign_in(code, error);
    }

    gss::SignInStatus DriveService::poll_sign_in(const gss::DeviceCode &code, std::string &error)
    {
        if (!m_signIn) { error = "Sign-in was not started."; return gss::SignInStatus::Error; }
        return m_signIn->poll_sign_in(code, error);
    }

    bool DriveService::needs_sign_in(gss::Cloud &cloud) { return static_cast<gss::DriveCloud &>(cloud).needs_sign_in(); }

    void DriveService::sign_out()
    {
        std::string current;
        m_secrets.get("drive.refresh_token", current);
        bool borrowed;
        {
            std::lock_guard<std::mutex> guard(m_loginLock);
            borrowed = m_borrowed;
        }
        if (borrowed && !current.empty()) { m_secrets.set("drive.rclone_off", current); }   // not taken from the file again until the file holds another token
        m_secrets.erase("drive.refresh_token");
        std::lock_guard<std::mutex> guard(m_shared.lock);
        m_shared.token.clear();
        m_shared.dirIds.clear();
    }
} // namespace gssui
