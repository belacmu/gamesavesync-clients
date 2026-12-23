// The app's shared state, used by every screen. Internal.
#pragma once
#include "gssui/app.hpp"
#include "gssui/theme.hpp"
#include "gssui/widgets.hpp"

#include "gss/json.hpp"
#include "gss/recipe.hpp"
#include "gss/sync.hpp"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gssui
{
    enum class StatusKind { Unknown, Checking, Syncing, InSync, Upload, Download, Conflict, NotAdded, NeedsSignIn, Unsupported, Error, Nothing, Waiting, Offline };

    /// What the app knows about updates; the screens only read this.
    struct UpdateInfo
    {
        enum class State { Unknown, Checking, UpToDate, Available, Working, Installed, Error } state{State::Unknown};
        std::string version;        // the newest release seen
        std::string notes;
        std::string message;        // plain words about the last problem or result
        bool required{false};       // this version is too old to sync: the update must come first
        bool has_program{false};    // the release has a package for this device
        bool has_job{false};        // ... and one for the background job (the Switch)
        bool needs_restart{false};  // something was installed that only runs after a restart
        double checked_at{0};
    };

    struct GameStatus
    {
        StatusKind kind{StatusKind::Unknown};
        std::string detail;       // one plain sentence
        std::string cloud_line;   // "Drive has a save from Macbook, 12 Oct 14:20, 4 files"
        std::string local_line;   // "4 files, changed 12 Oct 14:20"
        double checked_at{0};     // when the app last looked at this game
        std::string cloud_device; // which device made the newest save on Drive
        double cloud_time{0};     // when that save was made (epoch seconds)
        bool cloud_by_this_device{false};   // that save was made on this device (so it has been uploaded)
        bool stale{false};        // remembered from the last time anything looked, and being looked at again now
    };

    struct GameEntry
    {
        gss::Recipe recipe;
        const gss::Location *location{};   // this device's location, null if the recipe has none for this platform
        bool supported{};                  // a plain-folder location exists here
        bool added{};
        std::string root;                  // the chosen save folder when added
    };

    /// Runs one piece of slow work off the screen thread. Results are passed through the lambda's own captured state.
    class Worker
    {
        public:
            struct Data;
            ~Worker();
            bool start(std::function<void()> work);
        void set_stack_bytes(size_t bytes) { m_stack = bytes; }   // false if already busy
            bool busy() const { return m_busy; }
            void join();
            void set_progress(const std::string &text);
            std::string progress();

        private:
            std::atomic<bool> m_busy{false};
            Data *m_data{nullptr};
            size_t m_stack{2 * 1024 * 1024};
            std::mutex m_mutex;
            std::string m_progress;
    };

    struct SharedLibrary;   // shared_games.hpp
    struct ChosenCovers;    // covers.hpp

    struct Model
    {
        Platform plat;
        gss::Json config = gss::Json::object();
        std::vector<GameEntry> games;
        std::map<std::string, GameStatus> status;
        /// The pictures of the games, by game id (see covers.hpp). Only the screen thread touches this.
        struct Cover { std::shared_ptr<Image> image; bool loading{false}; bool tried{false}; bool chosen{false}; bool again{false}; double retry_at{0}; };
        std::map<std::string, Cover> covers;
        /// The pictures chosen for the games (Carryover's covers) and the ones still to be copied from or to the cloud (see covers.hpp; the screen thread's).
        std::shared_ptr<ChosenCovers> chosen_covers;
        /// The shared library's games that are not set up here, and whether to read them again (see shared_games.hpp; the screen thread's).
        std::shared_ptr<SharedLibrary> shared;
        bool shared_wanted{true};
        UpdateInfo update;
        bool update_wanted{false};   // this build looks for updates: the first look comes before the first sync
        std::string clock_warning;   // set at start when the clock looks wrong; never saved
        std::mutex logMutex;
        std::vector<std::string> log;
        bool quit{false};
        bool dirty{true};
        int revision{0};          // bumped when something that changes statuses happened (a sync, a restore, adding a game)

        explicit Model(Platform p) : plat(std::move(p)) {}

        std::string device() const;
        /// Stable id of this device in a shared Carryover library; made once, kept in config.json.
        std::string device_id() const { return config.get("device_id").str(); }
        void ensure_device_id();
            /// Tells the cloud service which folder this config uses (Carryover's or our own), so a Google login borrowed from Carryover starts in the right place.
            void apply_cloud_folder();
        /// The recipe folder that holds games.tsv (the game database), "" if there is none. Cheap: a listing, no reading.
        std::string gamedb_root() const;   // makes the id if Carryover's layout is on and there is none yet
        int keep() const;
        /// Copies of this device's saves kept on it before a download replaces them (Carryover's layout; 1 to 100, 5 unless the player chose).
        int safety_copies() const;
        /// Opens the cloud the way this device uses it: with a library of its own when the player does not share it (see carryover_attach_library).
        std::unique_ptr<gss::Cloud> open_cloud(std::string &problem);
        /// Carryover's "Library sharing": the list of games is shared between the devices through the cloud (on unless the player turned it off).
        bool share_library() const { return config.get("share_library").boolean(true); }
        /// Carryover's "Upload cover art and artwork to the cloud" (on unless turned off); part of sharing the library, so off with it.
        bool share_covers() const { return share_library() && config.get("share_covers").boolean(true); }
        /// The player's own SteamGridDB key, "" if there is none. Kept on this device only.
        std::string grid_key() const { return config.get("steamgriddb_key").str(); }
        std::string last_folder() const { return config.get("last_folder").str(); }

        void load();
        void save_config();
        /// Re-reads config.json (the app and the background job share it and each may have changed it since this copy was made). Call it before
        /// changing a setting and saving, so another process's changes are not written over; the job also calls it now and then to see them.
        void refresh_config();
        void reload_recipes();
        void add_log(const std::string &line);
        std::vector<std::string> log_copy();
        /// What syncing has done lately, newest first, one plain line each ("3 min ago  Uploaded Stardew Valley"). Kept in activity.txt in the data
        /// folder, so the background program's work shows in the window app too.
        void add_activity(const std::string &line);
        std::vector<std::string> activity_lines();
        GameEntry *find(const std::string &id);
        const GameEntry *find(const std::string &id) const;
        void set_root(const std::string &id, const std::string &locationId, const std::string &root);
        void remove_game(const std::string &id);
        /// How this device starts a game (kept in the device's config; it replaces what the recipe says for the location in use). Empty clears it. The location is remembered
        /// when the game has none chosen yet, so the setting applies to it.
        bool set_device_launch(const std::string &id, const gss::carryover::LaunchConfig &launch, const std::string &locationId, const std::vector<std::string> &processes = {});
        gss::Settings settings() const;
        GameStatus &status_of(const std::string &id) { return status[id]; }
        /// Shows what the last run found (status.json) straight away, marked stale, until this run has looked for itself.
        void remember_status();
    };

    /// A plain-text report of this device's state for pasting into a message: versions, mode, games, recipe status, recent log. No secrets.
    std::string make_diagnostics(Model &model, const std::string &mode, double lastChecked, bool otherBusy);

    /// "just now", "3 min ago", "2 h ago", or the date for older times.
    /// "812 B", "14 KB", "3.2 MB".
    std::string size_text(uint64_t bytes);
    std::string ago_text(double now, double then);
    /// "Anbernic RG34XX SP, 22 Nov 20:25 (3 min ago)": which device made the newest save, and when. "" when unknown.
    std::string last_save_text(const GameStatus &status, double now);

    /// One plain sentence about the background sync, from the files it leaves (status.json and the heartbeat alive.txt): "" when it is not running,
    /// otherwise "Background sync is running - last checked 3 min ago" (or the problem it has).
    /// A self-check for the person standing at a device with little time: every unknown that only a real device can answer, as PASS / FAIL lines with a plain
    /// note, plus what this platform adds. Written to selftest.txt; the answer to "did the one visit work?" is this file.
    std::string run_selftest(Model &model, double lastChecked);
    std::string background_summary(const std::string &statusJson, const std::string &aliveText, double now);

    /// A one-line message made to fit a screen that draws a single unwrapped, centred line (NextUI's show2.elf). The bracketed detail at the end is
    /// dropped (the activity list keeps it), a long line is cut with "...", and the font size shrinks with the length so it stays inside `usableWidth`
    /// pixels (the narrowest screen we ship for is 640 wide, so the default leaves a margin).
    struct ScreenLine { std::string text; int fontSize{28}; };
    ScreenLine line_for_screen(const std::string &message, int usableWidth = 560, int maxFont = 28, int minFont = 18);
    /// What a game's row says in plain words, from the point of view of "is my newest save here?".
    std::string game_line(const GameStatus &status, double now);

    /// The answer to the one question the app exists for: can I sit down and play with my newest save?
    enum class Ready { None, Ready, Catching, Attention, Paused };
    struct Readiness
    {
        Ready kind{Ready::None};
        std::string headline, detail;
    };
    /// True when Google has refused the saved sign-in (expired or revoked) for any game: the token is there, but it no longer works.
    bool sign_in_expired(const Model &model);
    Readiness make_readiness(const Model &model, double now, bool autoOn, double lastChecked);

    std::string format_time(double when);
    std::string status_word(StatusKind kind);
    Tone status_tone(StatusKind kind);
    /// Plain-words path shortening for the screen: keeps the end of a long path.
    std::string short_path(const std::string &path, size_t maxChars);
} // namespace gssui
