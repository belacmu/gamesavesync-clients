// Screens, navigation and the small dialogs every screen can use. Internal.
#pragma once
#include "gss/carryover_library.hpp"
#include "model.hpp"
#include "autosync.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gssui
{
    struct Nav;
    class Updater;

    struct Ctx
    {
        Model &model;
        Nav &nav;
        Worker &worker;     // the one background job slot; check busy() before starting work
        AutoSync &auto_sync;
        Updater &updater;
    };

    class Screen
    {
        public:
            virtual ~Screen() = default;
            virtual std::string title(const Model &) const = 0;
            virtual std::vector<Hint> hints(const Model &) const { return {}; }
            /// The height of the bar at the top; 0 for a screen that draws from the very top (a game's page, whose picture runs behind everything).
            virtual int header_height(const Metrics &m) const { return m.u(72); }
            /// Draws the bar at the top. The default is the screen's title with which Drive and which device this is.
            virtual void draw_header(Frame &f, Rect header, Ctx &ctx);
            virtual void draw(Frame &f, Rect content, Ctx &ctx) = 0;
            virtual void key(Ctx &, Key) {}
            virtual void text(Ctx &, uint32_t) {}
            virtual void hit(Ctx &, int) {}             // a click or tap on a registered hit area
            virtual void scroll(Ctx &, int) {}
            virtual void update(Ctx &, float) {}
            /// Whether this screen has compared the saves and is still acting on it: the automatic sync waits, or it would change them in between.
            virtual bool acting_on_saves() const { return false; }
            /// Whether leaving the program now would cut something off: a play session, a sync or a change to the shared library that this screen looks after.
            virtual bool busy_working() const { return acting_on_saves(); }
            virtual bool animated() const { return false; }
            virtual bool modal() const { return false; }
            virtual bool uses_menu() const { return false; }    // true: this screen handles + / Start itself instead of the app quitting
    };

    /// Screen changes are queued and applied after the current event, so a screen can safely remove itself.
    struct Nav
    {
        std::vector<std::shared_ptr<Screen>> stack;
        std::vector<std::function<void()>> pending;

        void push(std::unique_ptr<Screen> screen);
        void pop();
        void replace(std::unique_ptr<Screen> screen);
        void pop_to_root();
        void apply_pending();
        Screen *top() { return stack.empty() ? nullptr : stack.back().get(); }
    };

    // Replaced by the cloud service answering for itself (the Switch build has no RTTI).
    /// "A" on a controller, "Enter" on a keyboard, and so on.
    std::string button_name(const Model &m, Key key);
    Hint hint(const Model &m, Key key, const std::string &action);

    // ---- dialogs -------------------------------------------------------------------------------------------------
    struct DialogButton
    {
        std::string label;
        Tone tone{Tone::Accent};
    };

    /// A centred box with a message and one to three buttons. `choose` gets the button index, or -1 for Back. The last button is the one selected to begin with,
    /// unless `focus` names another (a question about deleting starts on "Cancel").
    std::unique_ptr<Screen> make_dialog(const std::string &title, const std::string &body, std::vector<DialogButton> buttons, std::function<void(Ctx &, int)> choose, Tone tone = Tone::Neutral, int focus = -1);
    /// Leaves the program, after asking when a game is being played or a sync runs (Carryover's "Close Carryover?").
    void ask_quit(Ctx &ctx);
    std::unique_ptr<Screen> make_message(const std::string &title, const std::string &body, Tone tone = Tone::Neutral);
    /// An on-screen keyboard a controller can drive; a physical keyboard types straight into it.
    std::unique_ptr<Screen> make_text_input(const std::string &title, const std::string &initial, size_t maxLength, std::function<void(Ctx &, const std::string &)> done);

    // ---- screens -------------------------------------------------------------------------------------------------
    std::unique_ptr<Screen> make_home();
    std::unique_ptr<Screen> make_game(const std::string &id);
    /// Asks whether `folder` is where the game's saves are on this device and makes it so. The screen it is called from is closed when a game that was already here changes.
    void open_save_folder_choice(Ctx &ctx, const std::string &gameId, const std::string &locationId, const std::string &folder);
    /// Carryover's "Delete game" questions. `recipeId` is this device's game, "" for one that is not set up here.
    void open_delete_from_library(Ctx &ctx, const std::string &recipeId, const std::string &name, const std::string &libraryId);
    std::unique_ptr<Screen> make_sync(const std::string &id);
    /// The way into a game: look at both sides as a sync does, then start it, wait, and save to Drive when it is over (see play.hpp).
    std::unique_ptr<Screen> make_play(const std::string &id);
    /// The end of a play session that began before this app (re)started: the screen that saves to Drive and shows how it went.
    std::unique_ptr<Screen> make_play_finish(const std::string &id);
    std::unique_ptr<Screen> make_versions(const std::string &id);
    /// Carryover's Devices page, read only: this device and the other devices the shared library knows.
    std::unique_ptr<Screen> make_devices();
    /// Carryover's Trash page: games deleted from the shared library, restorable for 30 days.
    std::unique_ptr<Screen> make_trash();
    /// A wait for a job on Drive: `job` runs on the worker, then the screen leaves and `done` is told how it went (and the reason when it did not).
    std::unique_ptr<Screen> make_working(const std::string &title, const std::string &text, std::function<bool(Model &, std::string &)> job, std::function<void(Ctx &, bool, const std::string &)> done);
    std::unique_ptr<Screen> make_add_game();
    /// The "where are the saves?" screen for a game that is already added, to pick another location or folder.
    std::unique_ptr<Screen> make_add_game_for(const std::string &gameId);
    /// A folder path made to fit: cut from the front, so that its end (the part that differs, and the part that is the same on other devices) always shows.
    std::string fit_end(Canvas &c, const std::string &path, const TextStyle &style, int width);
    /// "On your other devices" with each device and the end of its folder path (at most `most` lines). Returns where it ends.
    int draw_elsewhere(Frame &f, const std::vector<gss::carryover::Elsewhere> &others, int x, int y, int width, int most);
    std::unique_ptr<Screen> make_folder_picker(const std::string &title, const std::string &start, std::function<void(Ctx &, const std::string &)> chosen, std::vector<gss::carryover::Elsewhere> elsewhere = {});
    /// The "Go to" places the pickers offer: the platform's shortcuts that exist on this device.
    std::vector<std::string> browse_places(const Model &model);
    /// Like the folder picker, but the person chooses a file. Only files with one of `extensions` (lower case, no dot) are listed; an empty list lists every file.
    std::unique_ptr<Screen> make_file_picker(const std::string &title, const std::string &start, const std::vector<std::string> &extensions, std::function<void(Ctx &, const std::string &)> chosen);
    std::unique_ptr<Screen> make_sign_in();
    std::unique_ptr<Screen> make_settings();
    /// A list of rows like Settings': a label, its value, and what choosing it does. The rows are asked for again on every frame, so values stay current.
    struct RowSpec { std::string label, value; bool actionable{true}; std::function<void(Ctx &)> act; };
    std::unique_ptr<Screen> make_rows_screen(const std::string &title, std::function<std::vector<RowSpec>(Ctx &)> rows);
    /// A list of plain choices (a controller picks one with A). `chosen` gets the index. `current` is shown ticked.
    std::unique_ptr<Screen> make_choice_list(const std::string &title, const std::string &intro, std::vector<std::string> items, int current, std::function<void(Ctx &, int)> chosen);
    std::unique_ptr<Screen> make_log();
    std::unique_ptr<Screen> make_activity();

    // ---- helpers shared by screens --------------------------------------------------------------------------------
    /// The header and content area geometry for a canvas.
    struct Layout
    {
        Rect header, content, footer;
        static Layout make(const Canvas &c, const Metrics &m, int headerHeight);
    };

    /// Everything a read-only status check needs, copied so a worker can run it safely.
    struct GameJob
    {
        gss::Recipe recipe;
        std::string locationId;
        std::string root;
        gss::Settings settings;
        std::string dataDir;
        std::shared_ptr<gss::CarryoverBinding> binding;   // set (by carryover_prepare) when the game is kept in Carryover's layout
    };
    GameJob make_game_job(Model &model, const GameEntry &game);

    struct CheckResult
    {
        StatusKind kind{StatusKind::Unknown};
        std::string detail;
        std::string cloud_line;
        bool ok{false};
        gss::Plan plan;            // valid when ok
        gss::Pointer latest;
        bool has_latest{false};
        std::string problem;       // for kind == Error
        int local_files{0};
        int64_t local_newest{0};
        std::string timing;        // "[N s: open, prepare, plan]" for the log, so a slow look shows where the time went
    };
    /// Runs a read-only check. Safe to call from a worker thread.
    CheckResult run_check(Model &model, const GameJob &job);
    void apply_check(Model &model, const std::string &gameId, const CheckResult &result);
} // namespace gssui
