#include "autosync.hpp"
#include <chrono>
#include <cstdio>
#include "play.hpp"
#include "carryover_ui.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include "nav.hpp"

#include <algorithm>
#include <set>

namespace gssui
{
    namespace
    {
        double now_of(Model &m) { return m.plat.clock->now(); }
    }

    void AutoSync::note_input() { m_lastInput = now_of(m_model); }

    void AutoSync::sync_now()
    {
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported) { continue; }
            Entry &e = m_entries[g.recipe.id];
            e.want = true; e.full = true; e.retry_at = 0; e.errors = 0;
        }
        m_model.dirty = true;
    }

    void AutoSync::hold(const std::string &id)
    {
        sync_hold_write(m_model, id, SyncHold{});
        Entry &e = m_entries[id];
        e.want = true; e.full = true; e.retry_at = 0;   // one look, soon, to note what is being held
    }

    void AutoSync::release_holds()
    {
        for (const GameEntry &g : m_model.games) { sync_hold_release(m_model, g.recipe.id); }
    }

    void AutoSync::sync_all()
    {
        release_holds();
        sync_now();
        m_model.shared_wanted = true;   // Carryover reads the shared library with it
        m_batch.clear();
        for (const GameEntry &g : m_model.games) { if (g.added && g.supported) { m_batch.insert(g.recipe.id); } }
        m_batchTotal = static_cast<int>(m_batch.size());
    }

    bool AutoSync::sync_all_progress(int &done, int &total) const
    {
        total = m_batchTotal;
        done  = m_batchTotal - static_cast<int>(m_batch.size());
        return !m_batch.empty();
    }

    void AutoSync::cancel_sync_all()
    {
        if (m_batch.empty()) { return; }
        const int done = m_batchTotal - static_cast<int>(m_batch.size());
        for (const std::string &id : m_batch) { hold(id); }
        if (m_cancel) { m_cancel->store(true); }
        m_batch.clear();
        m_model.add_log("Sync cancelled after " + std::to_string(done) + (done == 1 ? " game" : " games"));
        m_model.dirty = true;
    }

    namespace
    {
        // What a failed cloud call means for the person. Not reaching Google at all is "offline" (Wi-Fi down or still coming up: retried quickly); a failed
        // secure handshake usually means a wrong date or time on the device and must say so; anything else keeps its own text.
        enum class NetFault { None, Offline, Secure };
        NetFault classify_network(const std::string &raw)
        {
            auto has = [&](const char *needle) { return raw.find(needle) != std::string::npos; };
            if (has("SSL") || has("ssl") || has("certificate") || has("TLS") || has("handshake") || has("peer")) { return NetFault::Secure; }
            if (has("resolve host") || has("Could not resolve") || has("Couldn't connect") || has("Connection refused") || has("timed out") || has("Timeout") ||
                has("unreachable") || has("Could not connect")) { return NetFault::Offline; }
            return NetFault::None;
        }
        const char *OFFLINE_TEXT = "Can't reach Google Drive right now. It will try again by itself.";
        const char *SECURE_TEXT  = "Can't make a secure connection to Google Drive. Check that this device's date and time are right.";
    }

    namespace
    {
        // "nxsave:<title id>[:user]" in a location's paths means the game's real Switch save data. Returns the lower-case title id.
        std::string title_of(const GameEntry &g)
        {
            if (!g.location) { return {}; }
            for (const std::string &path : g.location->paths)
            {
                if (path.compare(0, 7, "nxsave:") != 0) { continue; }
                const size_t colon = path.find(':', 7);
                std::string id = path.substr(7, colon == std::string::npos ? std::string::npos : colon - 7);
                for (char &c : id) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
                return id;
            }
            return {};
        }
    } // namespace


    // ---- keeping the app and the background job out of each other's way ----
    // Two small files in the data folder hold a time (epoch seconds). "app-open.txt" is refreshed every 5 s for as long as the app is open;
    // "job-busy.txt" is written by the job before it touches a save and refreshed while it works. A file older than its limit is ignored,
    // so a crash never blocks anything for long. The job never syncs while the app is open; the app waits while the job is busy.

    namespace
    {
        constexpr double APP_OPEN_FRESH = 20, JOB_BUSY_FRESH = 30;
        // How long the device is asked to stay awake for one game's finish: enough for a normal upload, never for ever.
        constexpr double AWAKE_MAX_SECONDS = 240;
        double file_age(Model &model, const char *name, double now)
        {
            std::string text;
            if (!model.plat.files || !model.plat.files->read(model.plat.data_dir, name, text) || text.empty()) { return 1e9; }
            return now - std::atof(text.c_str());
        }
        void stamp_file(Model &model, const char *name, double now)
        {
            if (model.plat.files) { model.plat.files->write(model.plat.data_dir, name, std::to_string(static_cast<long long>(now))); }
        }
    } // namespace

    AutoSync::~AutoSync()
    {
        if (m_model.plat.role == "app" && m_model.plat.files) { m_model.plat.files->remove(m_model.plat.data_dir, "app-open.txt"); }
        if (m_model.plat.role == "job" && m_model.plat.files) { m_model.plat.files->remove(m_model.plat.data_dir, "job-busy.txt"); }
    }

    bool AutoSync::other_busy() const
    {
        const double now = now_of(m_model);
        if (m_model.plat.role == "app") { return file_age(m_model, "job-busy.txt", now) < JOB_BUSY_FRESH; }
        if (m_model.plat.role == "job") { return file_age(m_model, "app-open.txt", now) < APP_OPEN_FRESH; }
        return false;
    }

    void AutoSync::heartbeat(double now)
    {
        if (m_model.plat.role == "job" && m_busyWritten && !m_running && !m_worker.busy())
        {
            // The job said it was busy but then found nothing to do: take that back at once.
            m_busyWritten = false;
            if (m_model.plat.files) { m_model.plat.files->remove(m_model.plat.data_dir, "job-busy.txt"); }
        }
        if (now - m_lastBeat < 5) { return; }
        if (m_model.plat.role == "app") { m_lastBeat = now; stamp_file(m_model, "app-open.txt", now); }
        else if (m_model.plat.role == "job" && (m_running || m_worker.busy())) { m_lastBeat = now; stamp_file(m_model, "job-busy.txt", now); }
    }

    /// Before touching any save: false if the other half is using them (try again soon).
    bool AutoSync::acquire(double now)
    {
        const std::string &role = m_model.plat.role;
        if (role.empty()) { return true; }
        if (now < m_lockRetryAt) { return false; }
        if (role == "job")
        {
            stamp_file(m_model, "job-busy.txt", now);   // say so first, then look: the app does the same in the other order
            m_lastBeat = now;
            m_busyWritten = true;
        }
        if (other_busy())
        {
            if (role == "job" && m_model.plat.files) { m_model.plat.files->remove(m_model.plat.data_dir, "job-busy.txt"); }
            m_lockRetryAt = now + 5;
            if (!m_waitLogged) { m_waitLogged = true; m_model.add_log(role == "job" ? "The app is open; the background job waits until it is closed." : "The background job is syncing; waiting for it to finish."); }
            return false;
        }
        m_waitLogged = false;
        return true;
    }

    std::string AutoSync::mode() const
    {
        const std::string chosen = m_model.config.get("mode").str();
        if (chosen == "observe" || chosen == "upload" || chosen == "full") { return chosen; }
        // A device that starts upload-only (the Switch job) is promoted to "full" once the app has put a newer save from Drive into a real
        // game save and read it back (config "download_proven"). An explicit "mode" in the config always wins.
        if (m_model.plat.default_mode == "upload" && m_model.config.get("download_proven").boolean(false)) { return "full"; }
        return m_model.plat.default_mode.empty() ? "full" : m_model.plat.default_mode;
    }

    void AutoSync::game_closed(const std::string &titleId)
    {
        std::string id = titleId;
        for (char &c : id) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported || title_of(g) != id) { continue; }
            Entry &e = m_entries[g.recipe.id];
            e.want = true; e.full = true; e.retry_at = 0; e.errors = 0;
        }
        m_model.dirty = true;
    }

    void AutoSync::home_pressed()
    {
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported || !title_of(g).empty()) { continue; }   // real titles wait for the game to close
            Entry &e = m_entries[g.recipe.id];
            e.want = true; e.retry_at = 0;
        }
        m_model.dirty = true;
    }

    namespace
    {
        /// When this start of the device began (the clock minus the uptime), or 0 when the platform cannot say.
        double boot_epoch(const Platform &p)
        {
            if (!p.uptime_seconds || !p.clock) { return 0; }
            const double up = p.uptime_seconds();
            return up >= 0 ? p.clock->now() - up : 0;
        }
    } // namespace

    void AutoSync::check_crash()
    {
        if (!m_model.plat.guard_crashes || !m_model.plat.files) { return; }
        std::string marker;
        if (!m_model.plat.files->read(m_model.plat.data_dir, "running.marker", marker)) { return; }
        m_model.plat.files->remove(m_model.plat.data_dir, "running.marker");
        // The marker is "<game>" and, where the device can say how long it has been up, "<game>\n<when this start of the device began>".
        const size_t newline = marker.find('\n');
        const std::string game = marker.substr(0, newline);
        const double wasEpoch = newline == std::string::npos ? 0 : std::atof(marker.c_str() + newline + 1);
        const double nowEpoch = boot_epoch(m_model.plat);
        const bool restarted  = wasEpoch > 0 && nowEpoch > 0 && std::fabs(nowEpoch - wasEpoch) > 120;
        std::string reason;
        if (restarted)
        {
            // The device was restarted since: a restart during a sync is how updates are tried, not a crash of this program. Restarts in a row during the same game's
            // sync still stop it (a crash that restarts the device would otherwise loop).
            int count = 1;
            std::string last;
            if (m_model.plat.files->read(m_model.plat.data_dir, "interrupted.marker", last))
            {
                const size_t space = last.rfind(' ');
                if (space != std::string::npos && last.substr(0, space) == game) { count = std::atoi(last.c_str() + space + 1) + 1; }
            }
            m_model.plat.files->write(m_model.plat.data_dir, "interrupted.marker", game + " " + std::to_string(count));
            if (count < 3)
            {
                m_model.add_log("A sync of " + game + " was cut short by a restart of the device; carrying on.");
                return;
            }
            reason = "Paused: syncing " + game + " was cut short by " + std::to_string(count) + " restarts in a row. Resume in the app when ready.";
        }
        else { reason = "Paused after a crash while syncing " + game + ". Resume in the app when ready."; }
        m_model.refresh_config();
        m_model.config.set("auto", false);
        m_model.config.set("paused_reason", reason);
        m_model.save_config();
        m_model.add_log(reason.substr(0, reason.find(" Resume")));
    }

    void AutoSync::sync_game_now(const std::string &id)
    {
        sync_hold_release(m_model, id);
        Entry &e = m_entries[id];
        e.want = true; e.full = true; e.retry_at = 0; e.errors = 0; e.conflict_told = false;
        m_model.dirty = true;
    }

    // How much slower to go: the user's battery choice, Low Power Mode, a long idle spell.
    double AutoSync::power_scale(const PowerState &power, bool &paused) const
    {
        paused = false;
        if (power.asleep) { paused = true; return 1; }
        if (power.low_power) { paused = true; return 1; }
        if (power.on_battery && m_model.config.get("battery").str() == "pause") { paused = true; return 1; }
        const double now  = now_of(m_model);
        const bool idle   = m_lastInput > 0 && now - m_lastInput > 20 * 60;
        return idle ? 3.0 : 1.0;
    }

    bool AutoSync::pending() const
    {
        if (m_running) { return true; }
        if (!enabled()) { return false; }
        const double now = now_of(m_model);
        for (const auto &[id, e] : m_entries) { if (e.want && now >= e.retry_at) { return true; } }
        return false;
    }

    double AutoSync::next_wake_seconds() const
    {
        if (!enabled()) { return 3600; }
        if (m_running || m_worker.busy()) { return 0.2; }
        const double now = now_of(m_model);
        double soonest   = 3600;
        auto consider    = [&](double at) { soonest = std::min(soonest, std::max(0.0, at - now)); };
        consider(m_nextScan);
        consider(m_nextPoll);
        if (m_model.plat.watch_games && m_model.plat.any_running) { consider(m_nextWatch); }
        if (m_awakeHeld) { consider(m_awakeSince + AWAKE_MAX_SECONDS); }
        if (m_model.plat.frontend_visible) { consider(m_lastMenuLook + 2); }   // so the menu coming back is noticed within seconds
        for (const auto &[id, e] : m_entries) { if (e.want) { consider(e.retry_at); } }
        return soonest;
    }

    void AutoSync::drain(double now)
    {
        if (!m_shared) { return; }
        std::vector<Item> items;
        bool finished = false;
        {
            std::lock_guard<std::mutex> lock(m_shared->mutex);
            items.swap(m_shared->done);
            finished = m_shared->finished;
        }
        for (const Item &item : items)
        {
            if (item.type == Item::Type::Feed)
            {
                m_feedTried = true;
                if (!item.feed_ok)
                {
                    // The feed could not be read: no connection yet (Wi-Fi still coming up), a position gone stale, or a cloud that has none. Never give up for good:
                    // check every game on each poll meanwhile, and try the feed again after a growing wait (30 s, 60 s, ... at most 30 min).
                    ++m_feedFailures;
                    m_feedWorks = false; m_feedToken.clear();
                    m_feedRetryAt = now + std::min(1800.0, 30.0 * static_cast<double>(1 << std::min(m_feedFailures, 6)));
                    m_model.add_log(std::string(item.feed_init ? "change feed: not reachable yet" : "change feed: lost its place or failed") + "; every game is checked on each poll, and the feed is tried again later");
                    if (!item.feed_init) { for (const GameEntry &g : m_model.games) { if (g.added && g.supported) { Entry &ge = m_entries[g.recipe.id]; ge.want = true; ge.full = false; ge.retry_at = 0; } } }
                }
                else
                {
                    if (item.feed_init) { m_model.add_log("change feed: started"); }
                    if (!item.games.empty())
                    {
                        std::string list;
                        for (const std::string &game : item.games) { list += (list.empty() ? "" : ", ") + game; }
                        m_model.add_log("change feed: changed on the cloud: " + list);
                    }
                    m_feedWorks = !item.token.empty(); m_feedFailures = 0; m_feedToken = item.token;
                    for (const std::string &name : item.games)
                    {
                        // The feed names a game by its cloud folder: our own layout's is the game's id, Carryover's is the key the game was registered under.
                        const std::string mapped = carryover_enabled(m_model) ? carryover_game_for_key(m_model, name) : std::string();
                        Entry &ge = m_entries[mapped.empty() ? name : mapped]; ge.want = true; ge.full = false; ge.retry_at = 0;
                    }
                    m_lastChecked = now;
                }
                m_model.dirty = true;
                continue;
            }
            if (item.type == Item::Type::Lock)
            {
                if (!item.held_by.empty())
                {
                    const GameEntry *game = m_model.find(item.id);
                    const std::string name = game ? game->recipe.name : item.id;
                    m_model.add_log(name + " is being played on " + item.held_by + " too; this device did not take over the lock. Open the app after playing if it asks which save to keep.");
                    if (m_model.plat.notify) { m_model.plat.notify("GameSaveSync", name + " is also being played on " + item.held_by + ". If both change it, you will choose which save to keep."); }
                }
                continue;
            }
            Entry &e = m_entries[item.id];
            if (item.type == Item::Type::Sync) { m_finishing.erase(item.id); }
            if (item.type == Item::Type::Sync)
            {
                // The sync may have learned that the game was renamed on another device.
                const std::map<std::string, std::string> names = carryover_names(m_model);
                const auto renamed = names.find(item.id);
                const GameEntry *known = m_model.find(item.id);
                if (known && renamed != names.end() && renamed->second != known->recipe.name) { m_model.reload_recipes(); ++m_model.revision; }
            }
            if (item.type == Item::Type::Sync && !item.waiting && m_batch.erase(item.id) && m_batch.empty()) { m_model.add_log("Synced " + std::to_string(m_batchTotal) + (m_batchTotal == 1 ? " game" : " games")); }
            if (item.type == Item::Type::Scan)
            {
                if (!item.changed) { e.prev_sig.clear(); continue; }
                // A real title's save is locked while its game runs and scanned only now and then: a change seen there is final (nothing is writing it).
                { const GameEntry *scanned = m_model.find(item.id); if (scanned && !title_of(*scanned).empty()) { e.want = true; e.prev_sig.clear(); continue; } }
                // A changed folder must stay unchanged for a few seconds first, so a game still writing is not caught half-way.
                if (item.signature != e.prev_sig) { e.prev_sig = item.signature; e.unstable_until = now + m_model.plat.settle_seconds; m_nextScan = std::min(m_nextScan, now + m_model.plat.settle_seconds); }
                else if (now >= e.unstable_until) { e.want = true; e.prev_sig.clear(); }
                continue;
            }

            GameStatus &st = m_model.status_of(item.id);
            m_lastChecked  = now;
            st.checked_at  = now;
            const bool wasStale = st.stale;
            st.stale       = false;
            if (!item.quiet || wasStale || st.kind == StatusKind::Syncing || st.kind == StatusKind::Checking || st.kind == StatusKind::Unknown)
            {
                st.kind = item.kind;
                if (!item.detail.empty()) { st.detail = item.detail; }
            }
            if (!item.cloud_line.empty()) { st.cloud_line = item.cloud_line; }
            if (!item.cloud_device.empty()) { st.cloud_device = item.cloud_device; st.cloud_time = item.cloud_time; st.cloud_by_this_device = item.cloud_by_this; }
            if (!item.local_line.empty()) { st.local_line = item.local_line; }
            if (!item.log.empty()) { m_model.add_log(item.log); }
            if (!item.activity.empty()) { m_model.add_activity(item.activity); }

            if (item.observed) { e.retry_at = now + 900; }   // do not look again every scan
            if (item.error)
            {
                ++e.errors; e.want = true;
                // Not reaching Drive is usually Wi-Fi still coming up: try again quickly at first (5, 10, 20, 40 s), then back off.
                e.retry_at = now + (item.kind == StatusKind::Offline && e.errors <= 4 ? 5.0 * (1 << (e.errors - 1)) : std::min(600.0, 30.0 * (1 << std::min(e.errors, 5))));
            }
            else { e.errors = 0; }
            if (item.needs_sign_in)
            {
                e.want = false;
                // Tell the player once per episode, in the places they will see (the activity list, and the platform's on-screen message): the saved
                // sign-in is gone or expired (Google drops it after a week while its app is in Testing mode) and nothing syncs until they sign in again.
                if (!m_signInTold)
                {
                    m_signInTold = true;
                    m_model.add_log("Google Drive sign-in is needed again; nothing syncs until then.");
                    m_model.add_activity("Sign in to Google Drive again: open GameSaveSync");
                }
            }
            else if (item.kind == StatusKind::InSync) { m_signInTold = false; }
            if (item.waiting) { e.want = true; e.retry_at = now + 15; }
            if (item.conflict && !e.conflict_told)
            {
                e.conflict_told = true;
                const GameEntry *game = m_model.find(item.id);
                const std::string name = game ? game->recipe.name : item.id;
                m_model.add_log(name + " needs your decision: both this device and Drive changed.");
                if (m_model.plat.notify) { m_model.plat.notify("GameSaveSync needs you", name + ": both this device and Drive changed. Open the app to choose which save to keep."); }
            }
            if (!item.conflict) { e.conflict_told = false; }
            m_model.dirty = true;
        }
        if (finished && !m_worker.busy())
        {
            m_running = m_syncing = false; m_shared.reset();
            if (m_model.plat.role == "job" && m_model.plat.files) { m_model.plat.files->remove(m_model.plat.data_dir, "job-busy.txt"); }
            if (m_model.plat.guard_crashes && m_model.plat.files)
            {
                m_model.plat.files->remove(m_model.plat.data_dir, "running.marker");
                m_model.plat.files->remove(m_model.plat.data_dir, "interrupted.marker");   // a sync that completes ends any run of restarts
            }
        }
    }

    void AutoSync::update()
    {
        const double now = now_of(m_model);
        drain(now);
        heartbeat(now);
        watch(now);
        update_awake(now);
        // Back at the system's menu after a game: the game has stopped writing its saves, so look at every game now (a full look; uploads go first; Wi-Fi may
        // still be coming up, in which case the quick retries below catch it). The menu is told apart from a running game by the platform.
        if (m_model.plat.frontend_visible && now - m_lastMenuLook >= 2)
        {
            m_lastMenuLook = now;
            const bool visible = m_model.plat.frontend_visible();
            if (!visible) { m_menuSeenAway = true; }
            if (visible && !m_menuWas && m_menuSeenAway)
            {
                m_menuSeenAway = false;
                m_model.add_log("Back at the menu; checking the saves now.");
                for (const GameEntry &g : m_model.games)
                {
                    if (!g.added || !g.supported) { continue; }
                    Entry &e = m_entries[g.recipe.id];
                    e.want = true; e.full = true; e.retry_at = now + 2; e.errors = 0;   // a full look: never rely on the cheap probe for a save a game has just written
                }
            }
            m_menuWas = visible;
        }
        if (!enabled() || m_worker.busy() || m_running || m_foreground) { return; }
        // The first look for an update comes before the first sync (it may say this version must not sync). If that look cannot happen, 90 s at most.
        if (m_model.update_wanted && (m_model.update.state == UpdateInfo::State::Unknown || m_model.update.state == UpdateInfo::State::Checking))
        {
            if (m_updateWaitFrom < 0) { m_updateWaitFrom = now; }
            if (now - m_updateWaitFrom < 90) { return; }
        }
        // This version is older than the newest release says may write saves (a newer save format may be in use): wait for the update.
        if (m_model.update.required)
        {
            if (!m_waitLogged) { m_waitLogged = true; m_model.add_log("Syncing waits: this version of GameSaveSync is too old and must be updated first."); }
            return;
        }

        if (m_model.plat.role == "job" && now - m_lastConfigRead >= 60) { m_lastConfigRead = now; m_model.refresh_config(); }

        PowerState power;
        if (m_model.plat.power) { power = m_model.plat.power(); }
        bool paused = false;
        const double scale = power_scale(power, paused);
        if (paused) { return; }

        std::string problem;
        if (!m_model.plat.cloud->ready(problem) || !m_model.plat.cloud->signed_in()) { m_seenRevision = m_model.revision; return; }

        // Moving between power and battery changes how soon the next look should be, starting now.
        if (power.on_battery != m_wasOnBattery)
        {
            m_wasOnBattery = power.on_battery;
            m_nextScan = now + (power.on_battery ? m_model.plat.scan_seconds_battery : m_model.plat.scan_seconds_ac) * scale;
            m_nextPoll = now + (power.on_battery ? m_model.plat.poll_seconds_battery : m_model.plat.poll_seconds_ac) * scale;
        }

        if (!m_started)
        {
            m_started = true;
            sync_now();
            m_nextScan = now + m_model.plat.scan_seconds_ac;
            m_nextPoll = now + m_model.plat.poll_seconds_ac * scale;
        }
        if (m_seenRevision != m_model.revision)
        {
            // Something changed saves, the sign-in or the list of games: look at everything.
            if (m_seenRevision >= 0) { sync_now(); }
            m_seenRevision = m_model.revision;
        }

        if (m_feedTried && !m_feedWorks && m_feedRetryAt > 0 && now >= m_feedRetryAt) { m_feedTried = false; m_feedRetryAt = 0; }   // time to try the feed again
        if (!m_feedTried && m_started) { start_feed(); return; }
        if (!m_lockQueue.empty())
        {
            // A game that started outside this app: its lock first (a small thing, and the sooner another device sees it the better).
            if (!acquire(now)) { return; }
            start_locks();
            return;
        }
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported) { continue; }
            Entry &e = m_entries[g.recipe.id];
            if (e.want && now >= e.retry_at)
            {
                if (!acquire(now)) { return; }
                start_sync(g.recipe.id);
                return;
            }
        }
        if (now >= m_nextScan)
        {
            m_nextScan = now + (power.on_battery ? m_model.plat.scan_seconds_battery : m_model.plat.scan_seconds_ac) * scale;
            if (!acquire(now)) { return; }
            const bool titles = now >= m_nextTitleScan;
            if (titles) { m_nextTitleScan = now + (power.on_battery ? 900.0 : 300.0) * scale; }
            start_scan(titles);
            return;
        }
        if (now >= m_nextPoll)
        {
            m_nextPoll = now + (power.on_battery ? m_model.plat.poll_seconds_battery : m_model.plat.poll_seconds_ac) * scale;
            // With the change feed one poll is a single cheap call, so look much more often: a newer save from another device is then noticed in about
            // half a minute (a quarter of the poll time, at least 20 s) instead of minutes.
            if (m_feedWorks) { m_nextPoll = now + std::max(20.0, (power.on_battery ? m_model.plat.poll_seconds_battery : m_model.plat.poll_seconds_ac) / 4.0) * scale; start_feed(); return; }   // one cheap call; only games it names are looked at
            for (const GameEntry &g : m_model.games) { if (g.added && g.supported) { Entry &e = m_entries[g.recipe.id]; e.want = true; e.full = false; e.retry_at = 0; } }
        }
    }

    void AutoSync::watch(double now)
    {
        if (!m_model.plat.watch_games || !m_model.plat.any_running || now < m_nextWatch) { return; }
        m_nextWatch = now + 3;   // a look at the running programs every few seconds: a game that closes is noticed at once, one that starts gets its lock soon
        if (!enabled()) { return; }
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported) { continue; }
            std::vector<std::string> programs = play_programs(m_model, g);
            const std::string title = title_of(g);
            if (!title.empty()) { programs.push_back("title:" + title); }
            if (programs.empty()) { continue; }
            const std::string &id = g.recipe.id;
            const bool running = m_model.plat.any_running(programs);
            PlayMarker marker;
            const bool hasMarker = play_marker_read(m_model, id, marker);
            if (running)
            {
                if (m_watching.count(id)) { continue; }
                if (hasMarker)
                {
                    if (marker.watched && !marker.ended) { m_watching.insert(id); }   // this program was restarted while the game ran: keep watching it
                    else if (marker.detached && !marker.ended)
                    {
                        // The app that started this game ended so the system could start it (the Switch), and the game is now seen running: from here the
                        // session is over the moment the game is gone. Without this the 90 s grace time counted from the start would hold the upload back
                        // after a short game (a minute of "checking" after you quit).
                        marker.watched = true;
                        play_marker_write(m_model, marker);
                        m_watching.insert(id);
                    }
                    continue;                                                       // a session of the app's own (or an unfinished one): not ours to start
                }
                if (!play_watch_begin(m_model, id)) { continue; }
                m_watching.insert(id);
                m_lockQueue.push_back(id);
                m_model.add_log(g.recipe.name + " started outside this app; its saves are held until it closes.");
            }
            else if (m_watching.count(id))
            {
                // The game is over: upload now and release the lock, without waiting for the next look.
                m_watching.erase(id);
                m_lockQueue.erase(std::remove(m_lockQueue.begin(), m_lockQueue.end(), id), m_lockQueue.end());
                Entry &e = m_entries[id];
                e.want = true; e.full = true; e.retry_at = 0; e.errors = 0;
                m_finishing.insert(id);
                m_model.add_log(g.recipe.name + " closed; saving it now.");
                m_model.dirty = true;
            }
        }
    }

    void AutoSync::update_awake(double now)
    {
        if (!m_model.plat.keep_awake) { return; }
        const bool want = !m_finishing.empty();
        if (want && !m_awakeHeld)
        {
            if (now < m_awakeBlockedUntil) { return; }
            m_awakeHeld = true; m_awakeSince = now;
            m_model.plat.keep_awake(true);
        }
        else if (m_awakeHeld && (!want || now - m_awakeSince > AWAKE_MAX_SECONDS))
        {
            m_awakeHeld = false;
            if (want) { m_awakeBlockedUntil = now + 60; m_finishing.clear(); m_model.add_log("Gave up keeping the device awake for the upload; it continues when it can."); }
            m_model.plat.keep_awake(false);
        }
    }

    void AutoSync::start_locks()
    {
        std::vector<std::pair<std::string, GameJob>> jobs;
        for (const std::string &id : m_lockQueue)
        {
            const GameEntry *game = m_model.find(id);
            if (game && m_watching.count(id)) { jobs.emplace_back(id, make_game_job(m_model, *game)); }
        }
        m_lockQueue.clear();
        if (jobs.empty()) { return; }
        m_shared  = std::make_shared<Shared>();
        m_running = true;
        Model *model = &m_model;
        auto shared  = m_shared;
        m_worker.start([model, jobs, shared]()
        {
            for (const auto &[id, job] : jobs)
            {
                Item item;
                item.type = Item::Type::Lock;
                item.id   = id;
                item.held_by = play_watch_lock(*model, job).held_by;
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->done.push_back(item);
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->finished = true;
        });
    }

    void AutoSync::start_feed()
    {
        m_shared  = std::make_shared<Shared>();
        m_running = true;
        Model *model = &m_model;
        auto shared  = m_shared;
        const std::string token = m_feedToken;
        m_worker.start([model, shared, token]()
        {
            Item item;
            item.type  = Item::Type::Feed;
            item.token = token;
            item.feed_init = token.empty();
            std::string problem;
            item.feed_ok = model->plat.cloud->changes(item.token, item.games, problem);
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(item);
            shared->finished = true;
        });
    }

    void AutoSync::start_scan(bool includeTitles)
    {
        std::vector<std::pair<std::string, GameJob>> jobs;
        std::set<std::string> orphans;   // games whose play session nobody is looking after any more: finished first (upload, release the lock)
        const double nowT = now_of(m_model);
        for (const GameEntry &g : m_model.games)
        {
            if (!g.added || !g.supported) { continue; }
            {
                // A game in a play session belongs to the session: its saves are uploaded when the game closes, not by the scheduler meanwhile.
                std::vector<std::string> programs = play_programs(m_model, g);
                const std::string title = title_of(g);
                if (!title.empty()) { programs.push_back("title:" + title); }
                const bool running = m_model.plat.any_running && !programs.empty() && m_model.plat.any_running(programs);
                if (play_active(m_model, g.recipe.id, nowT, running)) { continue; }
                if (play_orphan(m_model, g.recipe.id, nowT, running)) { orphans.insert(g.recipe.id); }
            }
            // A real title's save is locked while the game runs: do not even look at it. Mounting it is not free, and it normally changes only while the
            // game runs (looked at when the game closes, by the menu rule), so it is scanned on a slower clock than plain folders (a restore from a backup
            // tool is what this slower look is for).
            const std::string titleId = title_of(g);
            if (!titleId.empty() && !includeTitles) { continue; }
            if (!titleId.empty() && m_model.plat.any_running && m_model.plat.any_running({"title:" + titleId})) { continue; }
            jobs.emplace_back(g.recipe.id, make_game_job(m_model, g));
        }
        if (jobs.empty()) { return; }
        m_shared  = std::make_shared<Shared>();
        m_running = true;
        Model *model = &m_model;
        auto shared  = m_shared;
        m_worker.start([model, jobs, shared, orphans]()
        {
            for (const auto &[id, job] : jobs)
            {
                Item item;
                item.type = Item::Type::Scan;
                item.id   = id;
                if (orphans.count(id))
                {
                    const PlayEnd end = play_finish(*model, job);
                    if (!end.offline) { model->add_log("finished an unattended play session of " + id + ": " + end.message + (end.timing.empty() ? std::string() : " (" + end.timing + ")")); }
                    if (end.uploaded) { model->add_activity(job.recipe.name + " saved to Drive"); }
                    item.changed = true;   // look at it properly next
                }
                const gss::Location *location = job.recipe.find_location(job.locationId);
                if (location)
                {
                    GameJob prepared = job;
                    std::string error;
                    if (!carryover_prepare(*model, prepared, nullptr, error)) { item.changed = true; }   // not registered yet: the full check does that
                    else
                    {
                        gss::Sync sync(gss::Adapters{model->plat.files, nullptr, nullptr, model->plat.clock, model->plat.codec}, prepared.dataDir, prepared.settings);
                        gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
                        sync.local_changed(target, item.changed, item.signature, error);
                    }
                }
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->done.push_back(item);
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->finished = true;
        });
    }

    void AutoSync::start_sync(const std::string &id)
    {
        GameEntry *game = m_model.find(id);
        if (!game) { m_entries.erase(id); m_batch.erase(id); return; }
        Entry &e      = m_entries[id];
        {
            // Not while the game is being played from the app: the session uploads when the game closes.
            std::vector<std::string> running_programs = play_programs(m_model, *game);
            const std::string title = title_of(*game);
            if (!title.empty()) { running_programs.push_back("title:" + title); }
            const bool running = m_model.plat.any_running && !running_programs.empty() && m_model.plat.any_running(running_programs);
            if (play_active(m_model, id, now_of(m_model), running)) { e.want = true; e.retry_at = now_of(m_model) + 15; m_batch.erase(id); return; }
        }
        const bool full = e.full;
        e.want = false; e.full = false;
        m_shared  = std::make_shared<Shared>();
        m_running = m_syncing = true;
        { GameStatus &cur = m_model.status_of(id); if (!cur.stale && cur.kind != StatusKind::Conflict) { cur.kind = StatusKind::Syncing; } }   // a remembered state stays on screen, marked as being checked
        m_model.dirty = true;
        const GameJob job = make_game_job(m_model, *game);
        std::vector<std::string> programs = play_programs(m_model, *game);
        const std::string titleId = title_of(*game);
        if (!titleId.empty()) { programs.push_back("title:" + titleId); }
        const bool isTitle = !titleId.empty();
        // A play session nobody is looking after any more (the game was started by the system, or the program that started it is gone) is finished first.
        const bool orphan = play_orphan(m_model, id, now_of(m_model), m_model.plat.any_running && !programs.empty() && m_model.plat.any_running(programs));
        // "Upload only until a download is proven" protects a console's REAL save data (the first write into it is the one that cannot be tried first). Plain files on the SD
        // card (a homebrew program's folder) are backed up before every download like any others, so they sync both ways from the start.
        std::string mode = this->mode();
        if (!isTitle && mode == "upload") { mode = "full"; }
        if (m_model.plat.guard_crashes && m_model.plat.files)
        {
            const double epoch = boot_epoch(m_model.plat);
            m_model.plat.files->write(m_model.plat.data_dir, "running.marker", epoch > 0 ? id + "\n" + std::to_string(static_cast<long long>(epoch)) : id);
        }
        Model *model = &m_model;
        auto shared  = m_shared;
        m_cancel     = std::make_shared<std::atomic<bool>>(false);
        auto cancel  = m_cancel;
        const bool conflictKnown = e.conflict_told;
        const std::string thisDevice = m_model.device();
        m_worker.start([model, job, programs, shared, full, conflictKnown, isTitle, mode, thisDevice, orphan, cancel]()
        {
            Item item;
            item.type = Item::Type::Sync;
            item.id   = job.recipe.id;
            const std::string name = job.recipe.name;
            const auto checkStart = std::chrono::steady_clock::now();
            std::string phases;   // where the time of this check went, for the log: "connect 1.2 s, library 0.4 s, plan 3.0 s"
            auto lap = [&](const char *what)
            {
                static thread_local std::chrono::steady_clock::time_point last;
                const auto t = std::chrono::steady_clock::now();
                if (std::string(what) == "start") { last = t; return; }
                char buf[48]; std::snprintf(buf, sizeof(buf), "%s%s %.1f s", phases.empty() ? "" : ", ", what, std::chrono::duration<double>(t - last).count());
                phases += buf; last = t;
            };
            lap("start");
            auto finish = [&]()
            {
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - checkStart).count();
                if (!phases.empty() && (!item.log.empty() || seconds >= 3.0))   // a quick, quiet look is not worth a line; a slow one always is
                {
                    char total[32]; std::snprintf(total, sizeof(total), "%.1f s", seconds);
                    if (item.log.empty()) { item.log = name + ": looked at Drive and this device"; }
                    item.log += " [" + std::string(total) + ": " + phases + "]";
                }
                std::lock_guard<std::mutex> lock(shared->mutex); shared->done.push_back(item); shared->finished = true;
            };
            if (orphan && !(isTitle && model->plat.any_running && model->plat.any_running(programs)))
            {
                const PlayEnd end = play_finish(*model, job);
                if (!end.offline) { model->add_log("finished an unattended play session of " + job.recipe.id + ": " + end.message + (end.timing.empty() ? std::string() : " (" + end.timing + ")")); }
                if (end.uploaded) { item.activity = name + " saved to Drive"; }
            }

            // A real title's save is locked while the game runs: wait, do not even try.
            if (isTitle && model->plat.any_running && model->plat.any_running(programs))
            {
                item.kind = StatusKind::Waiting; item.waiting = true; item.detail = "Waiting for the game to close.";
                finish(); return;
            }
            // Cancelled by the player: left alone, with no need to connect, for as long as the saves are as they were.
            const char *HELD_TEXT = "Cancelled. It syncs when you sync it or play it, or when its saves change.";
            SyncHold held;
            const bool cancelledBefore = sync_hold_read(*model, job.recipe.id, held);
            if (cancelledBefore && !held.signature.empty())
            {
                GameJob offlineJob = job;
                std::string why, signature;
                bool changed = false;
                const gss::Location *where = job.recipe.find_location(job.locationId);
                if (where && carryover_prepare(*model, offlineJob, nullptr, why))
                {
                    gss::Sync local(gss::Adapters{model->plat.files, nullptr, nullptr, model->plat.clock, model->plat.codec}, offlineJob.dataDir, offlineJob.settings);
                    if (local.local_changed({&offlineJob.recipe, where, offlineJob.root, offlineJob.binding.get()}, changed, signature, why) && signature == held.signature)
                    {
                        item.kind = held.upload ? StatusKind::Upload : StatusKind::Download; item.detail = HELD_TEXT;
                        finish(); return;
                    }
                }
                sync_hold_release(*model, job.recipe.id);   // the saves changed: a new matter
            }
            std::string problem;
            if (!model->plat.cloud->ready(problem)) { item.kind = StatusKind::Error; item.detail = problem; item.error = true; item.log = name + ": " + problem; finish(); return; }
            if (!model->plat.cloud->signed_in()) { item.kind = StatusKind::NeedsSignIn; item.detail = "Sign in to " + model->plat.cloud->name() + " to sync this game."; item.needs_sign_in = true; finish(); return; }
            auto cloud = model->plat.cloud->open(problem);
            lap("connect");
            if (!cloud)
            {
                const NetFault fault = classify_network(problem);
                item.kind = fault == NetFault::Offline ? StatusKind::Offline : StatusKind::Error;
                item.detail = fault == NetFault::Offline ? OFFLINE_TEXT : fault == NetFault::Secure ? SECURE_TEXT : problem;
                item.error = true; item.log = name + ": " + problem; finish(); return;
            }

            GameJob prepared = job;
            std::string prepareError;
            const bool bound = carryover_prepare(*model, prepared, cloud.get(), prepareError);
            lap("library");
            gss::Sync sync(gss::Adapters{model->plat.files, cloud.get(), nullptr, model->plat.clock, model->plat.codec}, prepared.dataDir, prepared.settings);
            const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
            gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
            std::string error;
            auto fail = [&](const std::string &why)
            {
                if (model->plat.cloud->needs_sign_in(*cloud)) { item.kind = StatusKind::NeedsSignIn; item.detail = "Your Google sign-in has expired. Sign in again."; item.needs_sign_in = true; item.log = name + ": sign-in expired"; }
                else
                {
                    const std::string raw = why + (cloud->last_error().empty() ? "" : " (" + cloud->last_error() + ")");
                    const NetFault fault = classify_network(raw);
                    item.error = true;
                    item.kind  = fault == NetFault::Offline ? StatusKind::Offline : StatusKind::Error;
                    item.detail = fault == NetFault::Offline ? OFFLINE_TEXT : fault == NetFault::Secure ? SECURE_TEXT : raw;
                    item.log = name + ": " + raw;
                }
                finish();
            };
            if (!bound) { fail(prepareError); return; }

            if (cancelledBefore && held.signature.empty())
            {
                // Cancelled just now: note what waits, and the saves as they are.
                gss::Probe probe;
                bool changed = false;
                std::string signature;
                if (!sync.probe(target, probe, error) || !sync.local_changed(target, changed, signature, error)) { fail(error); return; }
                if (probe.local_changed != probe.cloud_changed)
                {
                    sync_hold_write(*model, job.recipe.id, SyncHold{signature, probe.local_changed});
                    item.kind = probe.local_changed ? StatusKind::Upload : StatusKind::Download; item.detail = HELD_TEXT;
                    finish(); return;
                }
                sync_hold_release(*model, job.recipe.id);   // nothing waits (or both sides changed, which is the player's to settle anyway)
            }

            if (!full)
            {
                gss::Probe probe;
                if (!sync.probe(target, probe, error)) { fail(error); return; }
                // The quick look says so itself: without words of its own, what an earlier failed look wrote ("Can't reach Google Drive") would stay under "in sync".
                if (!probe.needs_sync()) { item.quiet = true; item.kind = StatusKind::InSync; item.detail = "In sync."; finish(); return; }
            }
            gss::Plan plan;
            if (!sync.plan(target, plan, error)) { fail(error); return; }
            lap("plan");
            item.cloud_line = plan.has_latest ? "Drive has a save from " + plan.latest.device + ", " + format_time(plan.latest.time) + ", " + std::to_string(plan.latest.count) + " files" +
                                                  (plan.latest.summary_text.empty() ? "" : " (" + plan.latest.summary_text + ")")
                                              : "Nothing on Drive yet";
            item.local_line = plan.local.empty() ? "No saves in this folder yet" : std::to_string(plan.local.files.size()) + " files, changed " + format_time(static_cast<double>(plan.local.newest_mtime)) +
                                                  (plan.local_summary.empty() ? "" : " (" + plan.local_summary.text + ")");
            item.detail = plan.summary;
            if (plan.has_latest) { item.cloud_device = plan.latest.device; item.cloud_time = plan.latest.time; item.cloud_by_this = plan.latest.device == thisDevice; }

            switch (plan.action)
            {
                case gss::Action::NothingHere: item.kind = StatusKind::Nothing; item.detail = "No saves yet. Play the game and save; they will sync by themselves."; break;
                case gss::Action::InSync:
                    sync.execute(target, plan);     // refreshes what this device remembers, so later checks stay cheap
                    item.kind = StatusKind::InSync; item.detail = "In sync."; break;
                case gss::Action::Conflict:
                    item.kind = StatusKind::Conflict; item.conflict = true;
                    item.log  = name + ": conflict. " + item.cloud_line + "; this device: " + item.local_line;
                    item.detail = "Both this device and Drive changed. Open the game to choose which save to keep; the other is kept too.";
                    break;
                case gss::Action::Upload:
                case gss::Action::Download:
                {
                    if (mode == "observe" || (mode == "upload" && plan.action == gss::Action::Download))
                    {
                        item.observed = true;
                        item.kind     = plan.action == gss::Action::Upload ? StatusKind::Upload : StatusKind::Download;
                        item.detail   = mode == "observe" ? (plan.action == gss::Action::Upload ? "Observe mode: this device's save would be uploaded." : "Observe mode: Drive's newer save would be applied.")
                                                          : "Drive has a newer save. Automatic downloads are off; sync from the app to apply it.";
                        item.log      = name + ": " + item.detail;
                        break;
                    }
                    if (plan.action == gss::Action::Download && model->plat.any_running && !programs.empty() && model->plat.any_running(programs))
                    {
                        item.kind = StatusKind::Waiting; item.waiting = true;
                        item.detail = "Drive has a newer save, which will be applied as soon as the game is closed.";
                        break;
                    }
                    sync.set_cancel(cancel);
                    const gss::Outcome out = sync.execute(target, plan);
                    if (out.ok) { sync_hold_release(*model, job.recipe.id); }   // it got through (also past a late "Cancel")
                    if (out.cancelled)
                    {
                        item.kind = plan.action == gss::Action::Upload ? StatusKind::Upload : StatusKind::Download;
                        item.detail = out.message; item.log = name + ": sync cancelled";
                    }
                    else if (out.ok)
                    {
                        item.kind = StatusKind::InSync; item.detail = out.message;
                        item.log = name + ": " + out.message + (out.timing.empty() ? std::string() : " (" + out.timing + ")");
                        if (plan.action == gss::Action::Upload) { item.cloud_device = thisDevice; item.cloud_time = model->plat.clock->now(); item.cloud_by_this = true; }
                        if (plan.action == gss::Action::Upload) { item.cloud_line = "This device just uploaded " + std::to_string(plan.local.files.size()) + " files"; }
                        else { item.local_line = "Just updated from Drive"; }
                        item.activity = plan.action == gss::Action::Upload
                            ? name + " saved to Drive" + (plan.local_summary.text.empty() ? "" : " (" + plan.local_summary.text + ")")
                            : name + " updated from Drive" + (plan.latest.device.empty() ? "" : " (saved on " + plan.latest.device + ")");
                    }
                    else { fail(out.message); return; }
                    break;
                }
            }
            (void)conflictKnown;
            finish();
        });
    }
} // namespace gssui
