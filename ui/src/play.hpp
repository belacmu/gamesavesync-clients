// Playing a game from the app: sync before, take the "being played on this device" lock, start the game, wait, upload, release. Written once; what is platform
// specific is only the act of starting (Platform::launch_start) and knowing it is over (Platform::launch_running, or the game's processes for a system that starts
// the game itself), plus what the recipe says about how this platform starts this game. It follows Carryover's session model (internal/core/session.go): a play
// session is a marker on this device plus a lock in the cloud, and whichever program is running when the game is over (the app that started it, or a background
// program, if the app was closed or killed meanwhile) finishes it.
#pragma once
#include <atomic>
#include <memory>
#include "gss/launch.hpp"
#include "gss/sync.hpp"

#include <string>
#include <vector>

namespace gssui
{
    struct Model;
    struct GameJob;
    struct GameEntry;

    /// A play session on this device, kept in the data folder (`play-<game id>.json`) so the app and the background program both see it.
    struct PlayMarker
    {
        std::string game;          // recipe id
        double started{0};
        double heartbeat{0};       // the app that started the game touches this while it waits; 0 when nobody does (a system that starts the game itself)
        bool detached{false};      // the system started the game and this program is not waiting for it
        bool ended{false};         // the game is over but the upload or the release did not finish (offline): whoever sees this first finishes it
        bool watched{false};       // the background program saw the game running: it is over the moment the game is gone, no grace time
        bool by_app{false};        // this app started the game (not a session the background program noticed): the app that is started again when the game closes finishes it on screen
    };

    /// How long after the start, or the last heartbeat, a session still counts as being run by whoever started it.
    constexpr double PLAY_GRACE_SECONDS = 90;

    // A cancelled sync stays cancelled. Carryover only syncs when the player asks or plays; here the background sync would do it at its next look, so a cancel
    // leaves a note ("held-<id>.txt") that keeps it away from the game until the player syncs or plays it, or its saves change.
    struct SyncHold
    {
        std::string signature;   // the saves as they were when they were held; empty: cancelled just now, not looked at yet
        bool upload{true};       // what waits: an upload, or a download
    };
    bool sync_hold_read(Model &model, const std::string &gameId, SyncHold &out);
    void sync_hold_write(Model &model, const std::string &gameId, const SyncHold &hold);
    void sync_hold_release(Model &model, const std::string &gameId);

    bool play_marker_read(Model &model, const std::string &gameId, PlayMarker &out);
    void play_marker_write(Model &model, const PlayMarker &marker);
    void play_marker_clear(Model &model, const std::string &gameId);
    /// The games that have a marker.
    std::vector<std::string> play_marker_games(Model &model);

    /// The names any_running is asked about for a game's session: the recipe's processes, and the title the game is started as ("title:<id>", lower case: a retail game,
    /// or the forwarder a homebrew program is started through, which the console treats as a title of its own). A homebrew program started from this app by its file
    /// has no title of its own (the homebrew loader runs it inside the title the app itself ran in): while its session is open the name "switch:homebrew" stands for
    /// "that loader title is up and this app is not open".
    std::vector<std::string> play_programs(Model &model, const GameEntry &game);

    /// True while a play session of the game is in progress and someone is looking after it: the scheduler leaves the game's saves alone (the session uploads them).
    bool play_active(Model &model, const std::string &gameId, double now, bool gameRunning);
    /// True for a session nobody is looking after any more: its game is over (or the program that started it is gone and the game is not running), so it needs finishing.
    bool play_orphan(Model &model, const std::string &gameId, double now, bool gameRunning);

    /// What a location's launch settings make for this device: the game's own (a port's script) or, for a save kept as an emulator's, the emulator's command with the
    /// game's file. False, with the reason, if the recipe says nothing about starting the game here.
    bool launch_spec_for(const Model &model, const GameEntry &game, gss::LaunchSpec &out, std::string &error);
    /// Splits a location's launch settings into what is written for the game and what for its emulator (library.json keeps them in two places).
    void split_location_launch(const gss::Location &location, gss::carryover::LaunchConfig &game, gss::carryover::LaunchConfig &emulator);
    /// True if this device can start this game from the app: the platform can start things and the recipe says how.
    bool play_can_launch(const Model &model, const GameEntry &game);

    /// The start of a session, on a worker: registers the game in the shared library if needed, takes the cloud lock (a failure to is only logged: the game still
    /// starts, as in Carryover), and writes the marker. False only if the game cannot be bound or the marker cannot be written.
    bool play_begin(Model &model, const GameJob &job, bool detached, std::string &error);

    /// The cloud side of a session the background program noticed (the marker is written first, by `play_watch_begin`, on the calling thread: it is only a small file, and from
    /// then on the scheduler leaves the game's saves alone). On a worker. Takes the lock unless another device holds a current one: that one is left alone and its name is
    /// given, so the player can be told (the game is already running; Carryover's lock is a warning, not a block). Offline: nothing is taken and the game plays on.
    struct WatchLock
    {
        bool taken{false};
        bool offline{false};
        std::string held_by;       // another device's current lock on the game: its name ("another device" if it has none)
    };
    WatchLock play_watch_lock(Model &model, const GameJob &job);
    /// Writes the marker of a session the background program noticed (a detached, watched session). False if a session of the game already exists or the file cannot be written.
    bool play_watch_begin(Model &model, const std::string &gameId);

    struct PlayEnd
    {
        bool ok{true};
        bool uploaded{false};
        bool conflict{false};      // both sides changed: nothing was overwritten, the player decides in the app
        bool offline{false};       // the cloud could not be reached: the marker stays (ended) and the next run finishes it
        std::string message;
        std::string timing;        // where the time of the finish went (for the log)
        bool cancelled{false};     // the player stopped the upload: the session is over, the saves upload at a later sync
    };
    /// The end of a session, on a worker: uploads the saves when only this device changed them (never downloads, never overwrites on a conflict), releases the cloud lock,
    /// clears the marker. Offline, the marker is kept and marked ended.
    PlayEnd play_finish(Model &model, const GameJob &job, std::shared_ptr<std::atomic<bool>> cancel = {});
} // namespace gssui
