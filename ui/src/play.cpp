#include "play.hpp"

#include "carryover_ui.hpp"
#include "model.hpp"
#include "nav.hpp"

#include "gss/json.hpp"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cctype>

namespace gssui
{
    namespace
    {
        std::string marker_name(const std::string &gameId) { return "play-" + gameId + ".json"; }

        bool safe_id(const std::string &id) { return !id.empty() && id.find_first_of("/\\") == std::string::npos && id.find("..") == std::string::npos; }
    } // namespace

    bool play_marker_read(Model &model, const std::string &gameId, PlayMarker &out)
    {
        if (!model.plat.files || !safe_id(gameId)) { return false; }
        std::string text;
        gss::Json json;
        if (!model.plat.files->read(model.plat.data_dir, marker_name(gameId), text) || !gss::Json::parse(text, json) || !json.is_object()) { return false; }
        out.game      = gameId;
        out.started   = json.get("started").num(0);
        out.heartbeat = json.get("heartbeat").num(0);
        out.detached  = json.get("detached").boolean(false);
        out.ended     = json.get("ended").boolean(false);
        out.watched   = json.get("watched").boolean(false);
        out.by_app    = json.get("by_app").boolean(false);
        return true;
    }

    void play_marker_write(Model &model, const PlayMarker &marker)
    {
        if (!model.plat.files || !safe_id(marker.game)) { return; }
        gss::Json json = gss::Json::object();
        json.set("game", marker.game).set("started", marker.started).set("heartbeat", marker.heartbeat).set("detached", marker.detached).set("ended", marker.ended).set("watched", marker.watched).set("by_app", marker.by_app);
        model.plat.files->write(model.plat.data_dir, marker_name(marker.game), json.dump());
    }

    void play_marker_clear(Model &model, const std::string &gameId)
    {
        if (model.plat.files && safe_id(gameId)) { model.plat.files->remove(model.plat.data_dir, marker_name(gameId)); }
    }

    std::vector<std::string> play_marker_games(Model &model)
    {
        std::vector<std::string> out;
        std::vector<gss::FileEntry> entries;
        if (!model.plat.files || !model.plat.files->list(model.plat.data_dir, entries)) { return out; }
        for (const gss::FileEntry &entry : entries)
        {
            const std::string &name = entry.path;
            if (name.size() > 10 && name.compare(0, 5, "play-") == 0 && name.compare(name.size() - 5, 5, ".json") == 0) { out.push_back(name.substr(5, name.size() - 10)); }
        }
        return out;
    }

    // Someone is looking after the session: it is recent (the app touches the heartbeat while it waits; a system-started session has only its start), or the game is
    // still running (a long play with the program that started it gone: the saves must not be touched until the game is closed).
    static bool looked_after(const PlayMarker &marker, double now, bool gameRunning)
    {
        if (marker.ended) { return false; }
        if (gameRunning) { return true; }
        const double last = std::max(marker.started, marker.heartbeat);
        // Seen running, now gone: over. Unless the app that started it was started again by the system and is finishing it (it touches the heartbeat as it starts).
        if (marker.watched) { return marker.by_app && marker.heartbeat > 0 && last <= now && now - last < PLAY_GRACE_SECONDS; }
        return last <= now && now - last < PLAY_GRACE_SECONDS;
    }

    bool sync_hold_read(Model &model, const std::string &gameId, SyncHold &out)
    {
        std::string text;
        if (!model.plat.files || !model.plat.files->read(model.plat.data_dir, "held-" + gameId + ".txt", text)) { return false; }
        const size_t line = text.find('\n');
        out.upload    = text.compare(0, line, "download") != 0;
        out.signature = line == std::string::npos ? std::string() : text.substr(line + 1);
        return true;
    }

    void sync_hold_write(Model &model, const std::string &gameId, const SyncHold &hold)
    {
        if (model.plat.files) { model.plat.files->write(model.plat.data_dir, "held-" + gameId + ".txt", std::string(hold.upload ? "upload" : "download") + "\n" + hold.signature); }
    }

    void sync_hold_release(Model &model, const std::string &gameId)
    {
        SyncHold hold;
        if (sync_hold_read(model, gameId, hold)) { model.plat.files->remove(model.plat.data_dir, "held-" + gameId + ".txt"); }
    }

    bool play_active(Model &model, const std::string &gameId, double now, bool gameRunning)
    {
        PlayMarker marker;
        return play_marker_read(model, gameId, marker) && looked_after(marker, now, gameRunning);
    }

    std::vector<std::string> play_programs(Model &model, const GameEntry &game)
    {
        std::vector<std::string> programs = game.location ? game.location->processes : std::vector<std::string>{};
        gss::LaunchSpec spec;
        std::string error;
        if (!launch_spec_for(model, game, spec, error)) { return programs; }
        if (!spec.switch_title().empty())
        {
            std::string id = spec.switch_title();
            for (char &c : id) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
            programs.push_back("title:" + id);
        }
        else if (spec.homebrew())
        {
            PlayMarker marker;
            if (play_marker_read(model, game.recipe.id, marker) && marker.by_app && marker.detached && !marker.ended) { programs.push_back("switch:homebrew"); }
        }
        return programs;
    }

    bool play_orphan(Model &model, const std::string &gameId, double now, bool gameRunning)
    {
        PlayMarker marker;
        return play_marker_read(model, gameId, marker) && !looked_after(marker, now, gameRunning);
    }

    void split_location_launch(const gss::Location &location, gss::carryover::LaunchConfig &game, gss::carryover::LaunchConfig &emulator)
    {
        game = gss::carryover::LaunchConfig{};
        emulator = gss::carryover::LaunchConfig{};
        const bool viaEmulator = location.group == "emulation" && !location.emulator.empty() && location.platform != "switch";
        if (viaEmulator)
        {
            // The recipe's command is the emulator's; the game contributes only its file.
            emulator = location.launch;
            emulator.rom.clear();
            game.rom = location.launch.rom;
        }
        else { game = location.launch; }
    }

    // A game whose save is a Switch title's save data (nxsave:<title id>) is started by that title id when the recipe says nothing else.
    static std::string switch_title_of(const gss::Location &location)
    {
        for (const std::string &path : location.paths)
        {
            if (path.compare(0, 7, "nxsave:") != 0) { continue; }
            const size_t colon = path.find(':', 7);
            std::string id = path.substr(7, colon == std::string::npos ? std::string::npos : colon - 7);
            if (id.size() != 16) { continue; }
            for (char &c : id) { c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }
            return id;
        }
        return {};
    }

    bool launch_spec_for(const Model &model, const GameEntry &game, gss::LaunchSpec &out, std::string &error)
    {
        if (game.location && game.location->launch.empty())
        {
            const std::string title = switch_title_of(*game.location);
            if (!title.empty()) { out = gss::LaunchSpec{}; out.exe = "switch:" + title; if (!out.switch_title().empty()) { return true; } }
        }
        if (!game.location || game.location->launch.empty()) { error = "This game has no way to be started from here yet."; return false; }
        gss::carryover::LaunchConfig mine, emulator;
        split_location_launch(*game.location, mine, emulator);
        const bool viaEmulator = !emulator.empty();
        return gss::carryover::make_launch_spec(mine, viaEmulator ? &emulator : nullptr, model.plat.home_dir, out, error);
    }

    bool play_can_launch(const Model &model, const GameEntry &game)
    {
        if (!model.plat.launch_start || !game.added || !game.supported) { return false; }
        gss::LaunchSpec spec;
        std::string error;
        return launch_spec_for(model, game, spec, error);
    }

    bool play_begin(Model &model, const GameJob &job, bool detached, std::string &error)
    {
        sync_hold_release(model, job.recipe.id);   // playing it is asking for it to be synced
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        PlayMarker marker;
        marker.game     = job.recipe.id;
        marker.started  = now;
        marker.heartbeat = detached ? 0 : now;
        marker.detached = detached;
        marker.by_app   = true;
        // The marker first: from here on the scheduler and the background program leave the game's saves to this session.
        play_marker_write(model, marker);
        PlayMarker check;
        if (!play_marker_read(model, marker.game, check)) { error = "Could not write to this device's data folder."; return false; }

        std::string problem;
        const auto t0 = std::chrono::steady_clock::now();
        auto since = [](std::chrono::steady_clock::time_point from) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
        auto cloud = model.plat.cloud ? model.plat.cloud->open(problem) : nullptr;
        const double tOpen = since(t0);
        if (!cloud) { model.add_log("play " + job.recipe.id + ": no cloud lock (" + problem + ")"); return true; }
        GameJob prepared = job;
        std::string prepareError;
        if (!carryover_prepare(model, prepared, cloud.get(), prepareError))
        {
            model.add_log("play " + job.recipe.id + ": not registered, no cloud lock (" + prepareError + ")");
            return true;
        }
        const double tPrepare = since(t0) - tOpen;
        const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
        gss::Sync sync(gss::Adapters{model.plat.files, cloud.get(), nullptr, model.plat.clock, model.plat.codec}, prepared.dataDir, prepared.settings);
        const gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
        if (!sync.acquire_play_lock(target)) { model.add_log("play " + job.recipe.id + ": could not take the cloud lock; playing anyway"); }
        char timing[96];
        std::snprintf(timing, sizeof(timing), "[%.1f s: open %.1f s, prepare %.1f s, lock %.1f s]", since(t0), tOpen, tPrepare, since(t0) - tOpen - tPrepare);
        model.add_log("play " + job.recipe.id + ": ready to start " + timing);
        return true;
    }

    bool play_watch_begin(Model &model, const std::string &gameId)
    {
        sync_hold_release(model, gameId);   // playing it is asking for it to be synced
        PlayMarker existing;
        if (play_marker_read(model, gameId, existing)) { return false; }
        PlayMarker marker;
        marker.game     = gameId;
        marker.started  = model.plat.clock ? model.plat.clock->now() : 0;
        marker.detached = true;
        marker.watched  = true;
        play_marker_write(model, marker);
        PlayMarker check;
        return play_marker_read(model, gameId, check);
    }

    WatchLock play_watch_lock(Model &model, const GameJob &job)
    {
        WatchLock out;
        std::string problem;
        auto cloud = model.plat.cloud ? model.plat.cloud->open(problem) : nullptr;
        if (!cloud) { out.offline = true; model.add_log("watch " + job.recipe.id + ": no cloud lock (" + problem + ")"); return out; }
        GameJob prepared = job;
        std::string prepareError;
        if (!carryover_prepare(model, prepared, cloud.get(), prepareError)) { model.add_log("watch " + job.recipe.id + ": not registered, no cloud lock (" + prepareError + ")"); return out; }
        const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
        gss::Sync sync(gss::Adapters{model.plat.files, cloud.get(), nullptr, model.plat.clock, model.plat.codec}, prepared.dataDir, prepared.settings);
        const gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
        std::string other;
        if (sync.play_lock_elsewhere(target, other)) { out.held_by = other.empty() ? "another device" : other; return out; }
        out.taken = sync.acquire_play_lock(target);
        if (!out.taken) { model.add_log("watch " + job.recipe.id + ": could not take the cloud lock; the game plays on"); }
        return out;
    }

    PlayEnd play_finish(Model &model, const GameJob &job, std::shared_ptr<std::atomic<bool>> cancel)
    {
        PlayEnd end;
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        auto offline = [&](const std::string &why)
        {
            end.offline = true;
            end.message = "Could not reach Google Drive (" + why + "). The saves stay on this device and upload on the next sync.";
            PlayMarker marker;
            if (play_marker_read(model, job.recipe.id, marker)) { marker.ended = true; play_marker_write(model, marker); }
            else { marker.game = job.recipe.id; marker.started = now; marker.ended = true; play_marker_write(model, marker); }
            return end;
        };
        std::string problem;
        auto cloud = model.plat.cloud ? model.plat.cloud->open(problem) : nullptr;
        if (!cloud) { return offline(problem); }
        GameJob prepared = job;
        std::string prepareError;
        if (!carryover_prepare(model, prepared, cloud.get(), prepareError)) { return offline(prepareError); }
        const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
        gss::Sync sync(gss::Adapters{model.plat.files, cloud.get(), nullptr, model.plat.clock, model.plat.codec}, prepared.dataDir, prepared.settings);
        const gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
        sync.set_cancel(std::move(cancel));

        gss::Plan plan;
        std::string error;
        const auto lookStart = std::chrono::steady_clock::now();
        if (!sync.plan(target, plan, error)) { return offline(error); }
        char lookText[40];
        std::snprintf(lookText, sizeof(lookText), "look %.1f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - lookStart).count());
        end.timing = lookText;
        switch (plan.action)
        {
            case gss::Action::Upload:
            {
                const gss::Outcome outcome = sync.execute(target, plan, gss::Resolution::Skip);
                if (!outcome.timing.empty()) { end.timing += ", " + outcome.timing; }
                if (outcome.cancelled)
                {
                    end.cancelled = true;
                    end.message = "Upload cancelled. Your saves are safe on this device and will upload on the next sync.";
                    break;   // the session is over all the same: the lock is released and the marker cleared
                }
                if (!outcome.ok) { end.ok = false; end.message = outcome.message; return offline(outcome.message.empty() ? cloud->last_error() : outcome.message); }
                end.uploaded = true;
                end.message = job.recipe.name + " saved to Drive";
                break;
            }
            case gss::Action::Conflict:
                end.conflict = true;
                end.message = "Both this device and Drive changed " + job.recipe.name + ". Nothing was overwritten: open the app and choose which save to keep.";
                break;
            case gss::Action::Download:
                end.message = "Drive has a newer save of " + job.recipe.name + " than the one you played on. It was not downloaded over yours; sync to look at it.";
                break;
            default: end.message = "Nothing new to save."; break;
        }
        sync.release_play_lock(target);
        play_marker_clear(model, job.recipe.id);
        return end;
    }
} // namespace gssui
