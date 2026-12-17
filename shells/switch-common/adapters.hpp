// Switch adapters for the core: SD-card files, libcurl, a secrets file on the SD card, the console clock.
#pragma once
#include "gss/adapters.hpp"
#include "gss/cloud.hpp"

#include <functional>
#include <string>

namespace gssnx
{
    class SdFiles : public gss::FileAccess
    {
        public:
            std::unique_ptr<gss::Scratch> begin_scratch(const std::string &root, const std::string &path) override;
            /// How much memory unpacking a compressed save may use for its history. The app has plenty; the background job sets a small figure and a scratch file does the rest.
            size_t unpack_limit{8u << 20};
            size_t unpack_memory() const override { return unpack_limit; }
            bool exists(const std::string &root) override;
            bool make_dirs(const std::string &root) override;
            bool list(const std::string &root, std::vector<gss::FileEntry> &out) override;
            bool read(const std::string &root, const std::string &path, std::string &out) override;
            bool write(const std::string &root, const std::string &path, const std::string &data) override;
            bool remove(const std::string &root, const std::string &path) override;
            std::unique_ptr<gss::FileReader> begin_read(const std::string &root, const std::string &path) override;
            std::unique_ptr<gss::FileWriter> begin_write(const std::string &root, const std::string &path) override;
            void reopen(const std::string &root) override;
            void release(const std::string &root) override;
            bool children(const std::string &dir, std::vector<gss::DirEntry> &out) override;
    };

#ifndef GSS_NO_CURL
    /// libcurl with certificate checking ON, using the CA bundle shipped inside the app (romfs:/cacert.pem).
    class CurlHttp : public gss::Http
    {
        public:
            CurlHttp();
            ~CurlHttp() override;
            gss::HttpResponse perform(const gss::HttpRequest &request) override;
    };
#endif

    class SdSecrets : public gss::SecretStore
    {
        public:
            explicit SdSecrets(std::string path) : m_path(std::move(path)) {}
            bool get(const std::string &key, std::string &out) override;
            bool set(const std::string &key, const std::string &value) override;
            void erase(const std::string &key) override;

        private:
            std::string m_path;
    };

    class ConsoleClock : public gss::Clock
    {
        public:
            double now() override;
            std::string stamp() override;
            void sleep(double seconds) override;

        private:
            std::string m_last;
            int m_dup{0};
    };

    /// A process that keeps no service-manager session open (the background job) opens one around the moments the adapters
    /// start a service of their own (the account service when a save is first mounted). The app leaves this unset.
    void set_service_scope(std::function<void()> begin, std::function<void()> end);

    /// Replaces a file with new contents without ever leaving it missing (the old file stays as <name>.old). FAT cannot rename over a file, so this
    /// moves the old one aside first and puts it back if the new one cannot be moved in.
    bool replace_file(const std::string &target, const std::string &data, std::string &error);

    /// Which user profile's save data to use when a location does not name one (32 hex digits; empty = the first user that has the save).
    void set_preferred_user(const std::string &hex);
    /// Called just before a title's save is mounted: return true when that title is running right now (the save is then not mounted).
    void set_mount_guard(std::function<bool(unsigned long long titleId)> guard);
    struct NxUser { std::string id, name; };
    /// The console's user profiles with their nicknames (opens and closes the account service itself).
    std::vector<NxUser> list_users();

    /// Unmounts any mounted save data and releases the account service. Call once, before the app exits.
    void shutdown_save_data();

    std::string read_text_file(const std::string &path);
    bool is_dir(const std::string &path);
    /// Names of the sub-folders (is_dir true) and files directly inside a folder.
    bool list_folder(const std::string &path, std::vector<gss::CloudEntry> &out);
} // namespace gssnx
