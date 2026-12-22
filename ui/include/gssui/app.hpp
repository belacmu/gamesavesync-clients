// The whole application, written once. A shell creates a Platform, then each frame:
//   app.handle(event) for each input, app.update(dt), and if app.needs_redraw(): app.draw(canvas) and present it.
#pragma once
#include "gssui/canvas.hpp"
#include "gssui/input.hpp"

#include "gss/adapters.hpp"
#include "gss/update.hpp"
#include "gss/version.hpp"
#include "gss/cloud.hpp"
#include "gss/drive.hpp"
#include "gss/launch.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gssui
{
    /// How the app reaches the cloud. Google Drive in the real shells, a plain folder for tests and NAS users.
    class CloudService
    {
        public:
            virtual ~CloudService() = default;
            /// False with a plain-words problem if the service cannot be used yet (for example no client file).
            virtual bool ready(std::string &problem) = 0;
            virtual bool signed_in() = 0;
            /// A fresh connection for one job. Never share one between jobs.
            virtual std::unique_ptr<gss::Cloud> open(std::string &problem) = 0;
            virtual bool begin_sign_in(gss::DeviceCode &code, std::string &error) = 0;
            virtual gss::SignInStatus poll_sign_in(const gss::DeviceCode &code, std::string &error) = 0;
            virtual void sign_out() = 0;
            /// True if `cloud` (from open()) found its stored sign-in rejected, so the user must sign in again.
            virtual bool needs_sign_in(gss::Cloud &cloud) { (void)cloud; return false; }
            virtual std::string name() const = 0;   // "Google Drive"
            /// Cheap "did anything change?": one call that lists the games whose cloud save changed since `token` (empty token:
            /// just get a starting point). Returns false if the service cannot tell; the app then checks every game itself.
            virtual bool changes(std::string &token, std::vector<std::string> &games, std::string &problem) { (void)token; (void)games; (void)problem; return false; }
            /// Carryover's layout lives in Carryover's own cloud folder, ours in a folder of our own: the model says which one it uses (a service with one folder ignores this).
            virtual void use_carryover_folder(bool on) { (void)on; }
            /// How many cloud backups Carryover itself keeps per game (its settings.json "backupRetention"; 0 is off, its default): -1 when this service does not know.
            virtual int shared_backup_retention() { return -1; }
            /// Whose Google login this is, in words ("Carryover's Google login (gdrive)"), "" if the service has no such idea.
            virtual std::string login_source() { return {}; }
            /// False if the login cannot see files other apps made (so Carryover's folder would look empty). A folder or a login borrowed from Carryover sees everything.
            virtual bool sees_all_files() { return true; }
            /// Why the login borrowed from Carryover was not used, in words ("" if nothing was offered or it is in use).
            virtual std::string login_note() { return {}; }
    };

    /// Google Drive. Two ways to have a login, the first that works wins:
    ///  (1) Carryover's: an `rclone.conf` (and Carryover's `settings.json` beside it) found in one of `rcloneFiles`. Its token sees every file, so the cloud folder can be the one
    ///      Carryover's own apps use, and there is one sign-in for the whole fleet. Nothing to sign in to on the device: the file is the sign-in.
    ///  (2) This app's own: a Google client file found in one of `clientFiles`, and the device-code sign-in (scope drive.file: only sees what this app made).
    class DriveService : public CloudService
    {
        public:
            DriveService(gss::Http &http, gss::SecretStore &secrets, gss::Clock &clock, gss::FileAccess &files, std::vector<std::string> clientFiles, std::vector<std::string> rcloneFiles = {});
            bool ready(std::string &problem) override;
            bool signed_in() override;
            std::unique_ptr<gss::Cloud> open(std::string &problem) override;
            bool begin_sign_in(gss::DeviceCode &code, std::string &error) override;
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &code, std::string &error) override;
            void sign_out() override;
            bool needs_sign_in(gss::Cloud &cloud) override;
            std::string name() const override { return "Google Drive"; }
            bool changes(std::string &token, std::vector<std::string> &games, std::string &problem) override;
            void use_carryover_folder(bool on) override { m_carryoverFolder = on; }
            int shared_backup_retention() override;
            std::string login_source() override;
            bool sees_all_files() override;
            std::string login_note() override;
            /// Where the client file was found, or "" if none.
            std::string client_file_path() const;

        private:
            bool load_config(gss::DriveConfig &config, std::string &problem);
            bool load_rclone(gss::DriveConfig &config, std::string &why);
            bool read_first(const std::vector<std::string> &paths, std::string &data, std::string &dir) const;
            gss::Http &m_http;
            gss::SecretStore &m_secrets;
            gss::Clock &m_clock;
            gss::FileAccess &m_files;
            std::vector<std::string> m_clientFiles;
            std::vector<std::string> m_rcloneFiles;
            std::atomic<bool> m_carryoverFolder{false};
            std::atomic<int> m_sharedBackups{-1};
            std::mutex m_loginLock;                      // guards the three below, set by load_config
            std::string m_loginSource, m_loginNote;
            bool m_borrowed{false};                      // the login in use is Carryover's
            std::unique_ptr<gss::DriveCloud> m_signIn;   // kept between begin and poll
            gss::DriveShared m_shared;                   // token and folder ids reused by every job
    };

    /// A plain folder as the cloud (a NAS share, a Syncthing folder, or a test).
    class FolderService : public CloudService
    {
        public:
            FolderService(gss::FileAccess &files, std::string root) : m_files(files), m_root(std::move(root)) {}
            bool ready(std::string &) override { return true; }
            bool signed_in() override { return true; }
            std::unique_ptr<gss::Cloud> open(std::string &) override { return std::make_unique<gss::FolderCloud>(m_files, m_root); }
            bool begin_sign_in(gss::DeviceCode &, std::string &error) override { error = "A folder needs no sign-in."; return false; }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Error; }
            void sign_out() override {}
            std::string name() const override { return "Folder"; }

        private:
            gss::FileAccess &m_files;
            std::string m_root;
    };

    /// One line of a self-check: what was tried, whether it worked, and what to do or what was seen.
    struct SelfCheck
    {
        std::string name;
        bool ok{false};
        std::string note;
    };

    struct PowerState
    {
        bool on_battery{false};
        bool low_power{false};   // Low Power Mode or a battery saver: automatic syncing pauses
        bool asleep{false};      // the screen or machine is asleep: nothing runs
    };

    /// What a shell supplies. Pointers must outlive the App.
    /// A user profile on a device that has several (the Switch).
    struct UserChoice
    {
        std::string id;     // what to store in the config
        std::string name;   // what to show
    };

    /// A game installed on a console: its title id (16 hex digits, upper case) and the name the console shows for it.
    struct TitleInfo
    {
        std::string id;
        std::string name;
    };

    struct Platform
    {
        std::string id;                         // the recipe platform id: "mac", "switch", "knulli"
        std::string data_dir;                   // config.json, state.json, backups, log
        std::vector<std::string> recipe_dirs;   // where recipes (.json) are found, in priority order
        std::string browse_root;                // where the folder picker starts
        std::vector<std::string> browse_shortcuts;   // quick places in the folder picker
        bool controller_style{false};           // true: show A/B/X/Y in hints; false: Enter/Esc/Tab
        std::string menu_button{"+"};           // what the controller prints on the button that quits
        std::string version{GSS_VERSION};
        std::string default_device;             // the device name used until the user sets one ("Calebs MacBook", "Switch")
        std::string home_dir;                   // the system's home folder, if it has one ("/root", "/home/deck"): where the game database looks for standard save folders
        std::vector<std::string> save_search_roots;   // folders a game's own data lives under (a handheld's ports folder): searched a few levels deep for a game's save folders
        gss::Http *http{nullptr};                   // for fetching pictures (covers) from public sites; null: only pictures already kept on the device are used
        // A handheld's frontend, for adding games the way it keeps them (empty on other platforms: the old list of recipes is shown there):
        std::vector<std::string> port_script_dirs;          // where the launch scripts of ports (PortMaster) are kept; each *.sh is one port
        std::string port_launcher;                          // the program that runs a port's script (the script is its argument); "" = the script is run directly
        std::vector<std::string> emulator_launcher_dirs;    // where a system's launcher is: <dir>/<TAG>.pak/launch.sh, run with the game file as its argument
        std::string rom_saves_dir;                          // where the frontend keeps a game file's saves: <dir>/<TAG>/<game file name>.sav
        std::string emulator_prefix;                        // what the frontend's systems are called in the shared library: "NextUI" -> "NextUI GBA"

        // ---- automatic sync (all optional; the defaults suit a plugged-in desktop) ----
        std::function<PowerState()> power;                                          // null: always on power
        std::function<bool(const std::vector<std::string> &)> any_running;          // null: assume the game is closed
        std::function<std::vector<SelfCheck>()> selftest;   // null: no checks of its own; otherwise the checks only this platform can make (its menu, boot hook, Wi-Fi, mount, ...)
    std::function<bool()> frontend_visible;   // true while the system's own game menu is on screen (a handheld's frontend); null: not known. Coming back to it after a game triggers an immediate check.
    std::function<void(const std::string &line)> announce;   // null: nothing is shown when a sync finishes; otherwise one short line ("Stardew Valley saved to Drive")
    std::function<void(const std::string &title, const std::string &body)> notify;   // null: no system notification
        int scan_seconds_ac{20}, scan_seconds_battery{60};      // how often to look at the save folders (no network)
        int poll_seconds_ac{120}, poll_seconds_battery{600};    // how often to ask the cloud whether something is new
        int settle_seconds{8};                                  // quiet time a changed folder needs before it is synced
        /// A background program (the Switch job, the handheld daemon) that watches for a registered game starting outside this app (from the system's menu, a shortcut):
        /// it takes the game's "being played" lock in the cloud and holds the game's saves for the session, then uploads and releases the moment the game is gone.
        bool watch_games{false};
        /// Called with true while an upload (or the finish of a game's session) is in progress and the device should not go to sleep yet, false when it can. Called only on a
        /// change, never held for long (AutoSync gives up after a few minutes). Null: the platform cannot hold sleep off.
        std::function<void(bool)> keep_awake;

        // ---- for a headless background build (the Switch sysmodule) ----
        size_t worker_stack_bytes{2 * 1024 * 1024};   // stack of the worker thread; a small device sets this much lower
        std::string default_mode{"full"};              // "observe" (log only), "upload" (uploads only) or "full"; config "mode" overrides
        bool guard_crashes{false};                     // a marker file is kept while a sync runs; finding it at start means a crash, and syncing pauses
        std::function<double()> uptime_seconds;        // seconds since the device started. With it the marker also says which start of the device it was written in, so a restart of the device during a sync is not taken for a crash of this program. Empty: every leftover marker counts as a crash
        std::function<void(const std::string &)> on_status;   // gets a JSON status document whenever something changes
        std::function<void(const std::string &)> on_log;      // every line the app logs, for a persistent log file
        std::function<size_t()> heap_peak;                    // optional: peak heap use, included in the status document
        /// On a console where the app and the background job both run and could touch the same save: "app" or "job". They keep out of each
        /// other's way with two small files in data_dir (see AutoSync). Empty means nothing else to coordinate with.
        std::string role;
        // ---- background sync: the same engine running without the window (the Switch job, a handheld service, a Mac login item) ----
        std::function<bool()> background_enabled;                           // null: nothing to switch on this device
        std::function<bool(bool on, std::string &message)> background_set;  // turns it on or off; `message` says what happens next
        std::string background_help;                                        // plain words for the confirmation
        bool update_auto{false};                                            // updates install by themselves unless the config says otherwise
        // ---- updates (see gss/update.hpp); all optional ----
        int update_first_check_seconds{2};    // how long after start the first look for an update happens; syncing waits for it (it may say this version is too old)
        std::string update_public_key;        // hex; tests only: replaces the key built into the app
        std::string update_key;   // which package is for this install: "mac", "handheld-arm64", "switch-app"; empty = this build is not updated by itself
        /// Puts a downloaded, verified package onto this device (swaps the program's files). `message` says what happened; `restart` is set when the new
        /// version only runs after a restart. Called on the worker thread. Null = this platform installs nothing but recipes.
        std::function<bool(const std::string &key, const std::vector<gss::PackFile> &files, std::string &message, bool &restart)> install_update;
        std::function<void()> restart_app;   // start the new version and quit this one (null: the user is asked to restart by hand)
        /// One plain line about the other half of the app on a device where the sync also runs in the background (the Switch job); empty if none.
        std::function<std::string()> background_line;
        /// Devices with several user profiles (the Switch): which profile's save to sync. Null means there is nothing to choose.
        std::function<std::vector<UserChoice>()> list_users;
        std::function<void(const std::string &)> choose_user;   // told the stored choice at start and whenever it changes ("" = automatic)

        // ---- the games installed on this device, for a console (null: this device has no such list) ----
        /// Lists the installed games with the names the console shows. Slow (one question to the console per game): called on a worker thread, never on the screen thread.
        /// False, with a reason in words, if the console would not say.
        std::function<bool(std::vector<TitleInfo> &out, std::string &error)> list_titles;

        // ---- starting games from the app (all optional; null launch_start = this device cannot, and the app does not offer it) ----
        /// Starts the game; returns at once, the game runs on. The platform does whatever starting needs on its system: a handheld hands the screen to the game, a Switch asks
        /// the system to launch the title. False with a reason in words if it could not be started.
        std::function<bool(const gss::LaunchSpec &spec, std::string &error)> launch_start;
        /// True while the game that launch_start started is running. Asked every frame, so it must be cheap. Not asked when launch_detached.
        std::function<bool()> launch_running;
        /// Called once when launch_running says the game is over, so the platform can take the screen back.
        std::function<void()> launch_ended;
        /// The system starts the game and this program does not wait for it (a Switch: starting a title ends the app). The play session is then finished by the background
        /// program when it sees the game close, or by this app the next time it runs.
        bool launch_detached{false};

        gss::FileAccess *files{};
        gss::Clock *clock{};
        gss::Codec *codec{};
        CloudService *cloud{};
    };

    struct Model;

    class App
    {
        public:
            explicit App(Platform platform);
            ~App();

            void handle(const Event &event);
            void update(float seconds);
            void draw(Canvas &canvas);
            bool needs_redraw() const;
            bool wants_quit() const;
            /// How many screens are stacked (1 = the home screen). For tests.
            int screen_depth() const;
            /// The app's state. For tests.
            Model &model();
            /// The title of the screen on top (a game's screen is titled with the game's name). For tests.
            std::string screen_title() const;
            /// True while a background job (a network check, a sync) is running.
            bool busy() const;
            /// True when nothing is running and nothing is due right now (useful for tests and for shells deciding to sleep).
            bool quiet() const;
            /// Seconds until the app next wants update() called (0 = now). Lets a shell sleep instead of spinning.
            double next_wake_seconds() const;

            // ---- triggers from a shell (all safe to call from the thread that calls update) ----
            /// A game process ended. `titleId` is the hex title id; games whose location is that title's save data are synced.
            void game_closed(const std::string &titleId);
            /// The HOME menu came up: games kept in plain folders are synced now (they have no lock on their saves).
            void home_pressed();
            /// "Sync now" from an overlay or a file: look at everything immediately.
            void sync_now();
            /// A request document: {"cmd":"sync_now"}, {"cmd":"pause"}, {"cmd":"resume"}, {"cmd":"sync_game","game":"id"}.
            void request(const std::string &json);
            /// The status document (the same text handed to Platform::on_status).
            std::string status_json() const;

            /// For a shell's menu-bar item or tray: a one-line state and whether anything needs the user.
            struct Summary
            {
                std::string text;        // "All 2 games in sync", "Syncing...", "Stardew Valley needs your decision", ...
                bool needs_attention{false};
                bool syncing{false};
                bool signed_out{false};
            };
            Summary summary() const;
            bool auto_enabled() const;
            void set_auto_enabled(bool on);

            /// For tests: jump through the app without input.
            struct Impl;
            Impl &impl() { return *m_impl; }

        private:
            std::unique_ptr<Impl> m_impl;
    };
} // namespace gssui
