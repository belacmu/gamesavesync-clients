// Google Drive as a Cloud. Written for this project (not derived from JKSV), using only the Http adapter.
//
// Layout on Drive: <root_name>/<path>, for example SaveSync/insaniquarium/latest.json (root_name may be a path of several folders: "Games/Carryover").
// A sign-in made by this app has the scope drive.file, so the app only ever sees what it created itself. A login borrowed from Carryover's rclone.conf (rclone.hpp)
// has the scope "drive" and sees every file, which is what sharing Carryover's folder needs; everything here works the same either way.
#pragma once
#include "gss/cloud.hpp"

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gss
{
    struct DriveConfig
    {
        std::string client_id;      // an OAuth client of type "TVs and Limited Input devices"
        std::string client_secret;
        std::string root_name{"SaveSync"};   // the folder (or "a/b" folders) everything lives in
        std::string root_folder_id;          // start from this folder instead of the top of My Drive (rclone's root_folder_id); "" for the top
    };

    struct DeviceCode
    {
        std::string device_code;
        std::string user_code;
        std::string url;            // where the user enters the code
        int expires_in{};
        int interval{5};
    };

    enum class SignInStatus { Waiting, SlowDown, Done, Expired, Denied, Error };

    /// What several short-lived DriveCloud objects can share: the access token and the folder ids already found.
    /// Saves a token request and the folder lookups on every job. Stale ids are detected and dropped automatically.
    struct DriveShared
    {
        std::mutex lock;
        std::string token;
        double expires{};
        std::map<std::string, std::string> dirIds;
    };

    class DriveCloud : public Cloud
    {
        public:
            DriveCloud(Http &http, SecretStore &secrets, Clock &clock, DriveConfig config, DriveShared *shared = nullptr);

            // ---- sign-in (the shell shows the code and calls poll until Done) ----
            bool signed_in();
            bool begin_sign_in(DeviceCode &out, std::string &error);
            SignInStatus poll_sign_in(const DeviceCode &code, std::string &error);
            void sign_out();
            /// True after Google rejected the stored sign-in (revoked, or expired in Testing mode).
            bool needs_sign_in() const { return m_needsSignIn; }
            /// Forgets the folder listings and ids this object has kept. The apps open a new DriveCloud for each piece of work, so theirs never go stale; an object that
            /// lives for a long time (a test standing in for another device) calls this before it works again, or it would not see folders made by others meanwhile.
            void forget_cache() { m_children.clear(); m_dirIds.clear(); m_seeded = false; }

            // ---- Cloud ----
            Result list(const std::string &dir, std::vector<CloudEntry> &out) override;
            Result read(const std::string &path, std::string &out) override;
            bool write(const std::string &path, const std::string &data) override;
            /// A download in pieces: ranges of 256 KiB, so a big file is never in memory whole. The reader must not outlive this object.
            Result open_read(const std::string &path, std::unique_ptr<FileReader> &out) override;
            /// An upload in pieces: a file of up to 256 KiB goes in one request as write() does; a bigger one is a resumable upload in chunks of 256 KiB, and the
            /// file (or its new content) appears only when the last chunk is in. The writer must not outlive this object.
            std::unique_ptr<FileWriter> begin_write(const std::string &path) override;
            /// One cheap call that says which games had their latest.json change since `token`. An empty token just fetches a
            /// starting point (nothing is reported). False if it cannot tell (the caller then checks every game).
            bool changes_since(std::string &token, std::vector<std::string> &games);
            /// Moves to the Drive trash (restorable for 30 days), never a permanent delete.
            bool remove(const std::string &path) override;
            std::string last_error() const override { return m_lastError; }

        private:
            friend class DriveReader;
            friend class DriveWriter;
            Result list_once(const std::string &dir, std::vector<CloudEntry> &out);
            Result read_once(const std::string &path, std::string &out);
            bool write_once(const std::string &path, const std::string &data);
            bool remove_once(const std::string &path);
            void drop_shared_ids();
            void publish_ids();
            struct Item
            {
                std::string id;
                std::string name;
                bool is_dir{};
                uint64_t size{};
                double mtime{};
            };

            std::vector<std::string> root_parts() const;
            bool authorize(std::string &error);
            bool refresh_access_token(std::string &error);
            bool send(HttpRequest request, HttpResponse &response);
            bool children(const std::string &parentId, std::vector<Item> *&out);
            bool find_child(const std::string &parentId, const std::string &name, bool wantDir, Item &found, bool &exists);
            bool resolve_dir(const std::vector<std::string> &parts, bool create, std::string &idOut, bool &exists);
            bool create_folder(const std::string &parentId, const std::string &name, std::string &idOut);
            bool fail(const std::string &message);
            void forget(const std::string &parentId, const std::string &id);

            Http &m_http;
            SecretStore &m_secrets;
            Clock &m_clock;
            DriveConfig m_config;
            std::string m_accessToken;
            double m_accessExpires{};
            bool m_needsSignIn{};
            std::string m_lastError;
            std::map<std::string, std::vector<Item>> m_children;  // parent id -> listing, kept while this object lives
            std::map<std::string, std::string> m_dirIds;          // folder path -> id
            DriveShared *m_shared{};
            bool m_seeded{};                                      // true while m_dirIds came from the shared cache
    };
} // namespace gss
