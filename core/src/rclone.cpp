#include "gss/rclone.hpp"

#include "gss/json.hpp"

#include <map>

namespace gss
{
    namespace
    {
        // rclone's own, published Google OAuth client (rclone's backend/drive/drive.go: the secret is written there obscured; this is the revealed value). A remote made
        // without a client of its own has a token made for this client, and only this client can renew it.
        constexpr const char *RCLONE_CLIENT_ID     = "202264815644.apps.googleusercontent.com";
        constexpr const char *RCLONE_CLIENT_SECRET = "X4Z3ca8xfWDb1Voo-F9a7ZxJ";

        std::string trim(const std::string &s)
        {
            size_t a = 0, b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) { ++a; }
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) { --b; }
            return s.substr(a, b - a);
        }

        struct Section
        {
            std::string name;
            std::map<std::string, std::string> values;
        };

        std::vector<Section> parse_ini(const std::string &text)
        {
            std::vector<Section> sections;
            size_t at = 0;
            while (at <= text.size())
            {
                size_t end = text.find('\n', at);
                if (end == std::string::npos) { end = text.size(); }
                const std::string line = trim(text.substr(at, end - at));
                at = end + 1;
                if (line.empty() || line[0] == '#' || line[0] == ';') { continue; }
                if (line.front() == '[' && line.back() == ']')
                {
                    sections.push_back({trim(line.substr(1, line.size() - 2)), {}});
                    continue;
                }
                if (sections.empty()) { continue; }
                const size_t eq = line.find('=');
                if (eq == std::string::npos) { continue; }
                sections.back().values[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
            }
            return sections;
        }

        std::string value(const Section &s, const char *key)
        {
            auto found = s.values.find(key);
            return found == s.values.end() ? std::string() : found->second;
        }

        bool scope_has_full(const std::string &scope)
        {
            if (trim(scope).empty()) { return true; }   // rclone's default
            size_t at = 0;
            while (at <= scope.size())
            {
                size_t comma = scope.find(',', at);
                if (comma == std::string::npos) { comma = scope.size(); }
                if (trim(scope.substr(at, comma - at)) == "drive") { return true; }
                at = comma + 1;
            }
            return false;
        }
    } // namespace

    bool RcloneRemote::full_access() const { return scope_has_full(scope); }

    bool parse_rclone_conf(const std::string &text, std::vector<RcloneRemote> &out, std::string &error)
    {
        out.clear();
        if (trim(text).compare(0, 17, "RCLONE_ENCRYPT_V0") == 0)
        {
            error = "This rclone.conf is encrypted. Decrypt it first (rclone config encryption remove), then copy it again.";
            return false;
        }
        for (const Section &section : parse_ini(text))
        {
            if (value(section, "type") != "drive") { continue; }
            RcloneRemote remote;
            remote.name           = section.name;
            remote.scope          = value(section, "scope");
            remote.root_folder_id = value(section, "root_folder_id");
            const std::string id  = value(section, "client_id");
            if (id.empty())
            {
                remote.client_id     = RCLONE_CLIENT_ID;
                remote.client_secret = RCLONE_CLIENT_SECRET;
            }
            else
            {
                remote.client_id     = id;
                remote.client_secret = value(section, "client_secret");
            }
            Json token;
            if (Json::parse(value(section, "token"), token)) { remote.refresh_token = token.get("refresh_token").str(); }

            if (remote.refresh_token.empty()) { remote.unusable = "Carryover never finished signing in to this Google Drive. Sign in there first, then copy rclone.conf again."; }
            else if (!value(section, "team_drive").empty()) { remote.unusable = "This remote is a Google shared drive, which is not supported yet."; }
            else if (!value(section, "service_account_file").empty() || !value(section, "service_account_credentials").empty()) { remote.unusable = "This remote signs in as a service account, which is not supported."; }
            else if (remote.root_folder_id == "appDataFolder") { remote.unusable = "This remote uses Google's hidden app folder, which is not supported."; }
            else if (!remote.full_access()) { remote.unusable = "This remote's Google sign-in (scope " + remote.scope + ") cannot see the files other apps made, so it could not see Carryover's saves."; }
            out.push_back(std::move(remote));
        }
        if (out.empty()) { error = "This rclone.conf has no Google Drive remote."; return false; }
        return true;
    }

    bool parse_carryover_settings(const std::string &text, CarryoverSettings &out)
    {
        Json json;
        if (!Json::parse(text, json) || !json.is_object()) { return false; }
        // Carryover's settings always carry a device id and the remote's name; a different file called settings.json has neither.
        if (!json.has("deviceId") && !json.has("remote")) { return false; }
        out.remote = json.get("remote").str();
        out.root   = json.get("remoteRoot").str();
        if (json.has("backupRetention")) { out.backup_retention = static_cast<int>(json.get("backupRetention").num(-1)); }
        return true;
    }

    const RcloneRemote *choose_remote(const std::vector<RcloneRemote> &remotes, const std::string &preferred)
    {
        if (remotes.empty()) { return nullptr; }
        if (!preferred.empty())
        {
            for (const RcloneRemote &remote : remotes)
            {
                if (remote.name == preferred) { return &remote; }
            }
        }
        for (const RcloneRemote &remote : remotes)
        {
            if (remote.unusable.empty()) { return &remote; }
        }
        return &remotes.front();
    }

    std::string clean_root(const std::string &root)
    {
        std::string out;
        size_t at = 0;
        while (at <= root.size())
        {
            size_t slash = root.find('/', at);
            if (slash == std::string::npos) { slash = root.size(); }
            const std::string part = trim(root.substr(at, slash - at));
            if (!part.empty()) { out += (out.empty() ? "" : "/") + part; }
            at = slash + 1;
        }
        return out.empty() ? "Carryover" : out;
    }
} // namespace gss
