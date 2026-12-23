#include "model.hpp"
#include "gss/carryover.hpp"
#include "carryover_ui.hpp"
#include "gss/util.hpp"
#include "nav.hpp"

#include <pthread.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace gssui
{
    // ---- worker thread -----------------------------------------------------------------------------------------

    struct Worker::Data
    {
        pthread_t thread{};
        bool started{false};
        std::function<void()> work;
        Worker *owner{};
    };

    static void *run_work(void *arg)
    {
        Worker::Data *data = static_cast<Worker::Data *>(arg);
        data->work();
        return nullptr;
    }

    Worker::~Worker()
    {
        join();
        delete m_data;
    }

    void Worker::join()
    {
        if (m_data && m_data->started) { pthread_join(m_data->thread, nullptr); m_data->started = false; }
    }

    bool Worker::start(std::function<void()> work)
    {
        if (m_busy) { return false; }
        join();
        if (!m_data) { m_data = new Data(); }
        m_busy          = true;
        m_data->owner   = this;
        m_data->work    = [this, work]() { work(); m_busy = false; };
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, m_stack);      // 2 MB by default; a small device (the Switch background job) sets it much lower
        const int made = pthread_create(&m_data->thread, &attr, run_work, m_data);
        pthread_attr_destroy(&attr);
        if (made != 0) { m_busy = false; return false; }
        m_data->started = true;
        return true;
    }

    void Worker::set_progress(const std::string &text)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_progress = text;
    }

    std::string Worker::progress()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_progress;
    }

    // ---- model -------------------------------------------------------------------------------------------------

    std::string format_time(double when)
    {
        if (when <= 0) { return "unknown"; }
        const std::time_t t = static_cast<std::time_t>(when);
        std::tm local{};
        localtime_r(&t, &local);
        char buffer[40];
        std::strftime(buffer, sizeof(buffer), "%d %b %H:%M", &local);
        return buffer;
    }

    std::string status_word(StatusKind kind)
    {
        switch (kind)
        {
            case StatusKind::Unknown: return "Not checked";
            case StatusKind::Checking: return "Checking...";
            case StatusKind::Syncing: return "Syncing...";
            case StatusKind::Waiting: return "Waiting for the game";
            case StatusKind::InSync: return "";   // nothing to flag: saves being in step is the expected state
            case StatusKind::Upload: return "Ready to upload";
            case StatusKind::Download: return "Newer on Drive";
            case StatusKind::Conflict: return "Needs you";
            case StatusKind::NotAdded: return "Not added";
            case StatusKind::NeedsSignIn: return "Sign in needed";
            case StatusKind::Unsupported: return "Not supported yet";
            case StatusKind::Offline: return "Can't reach Drive";
            case StatusKind::Error: return "Problem";
            case StatusKind::Nothing: return "No saves yet";
        }
        return "";
    }

    Tone status_tone(StatusKind kind)
    {
        switch (kind)
        {
            case StatusKind::InSync: return Tone::Good;
            case StatusKind::Upload: case StatusKind::Download: return Tone::Accent;
            case StatusKind::Conflict: case StatusKind::NeedsSignIn: case StatusKind::Waiting: case StatusKind::Offline: return Tone::Warn;
            case StatusKind::Syncing: return Tone::Accent;
            case StatusKind::Error: return Tone::Bad;
            default: return Tone::Neutral;
        }
    }

    std::string short_path(const std::string &path, size_t maxChars)
    {
        if (path.size() <= maxChars) { return path; }
        std::string tail = path.substr(path.size() - (maxChars - 3));
        const size_t slash = tail.find('/');
        if (slash != std::string::npos && slash < 20) { tail = tail.substr(slash); }   // start at a folder boundary, not half way through a name
        return "..." + tail;
    }

    std::unique_ptr<gss::Cloud> Model::open_cloud(std::string &problem)
    {
        auto cloud = plat.cloud->open(problem);
        if (cloud) { carryover_attach_library(*this, *cloud); }
        return cloud;
    }
    std::string Model::device() const { return !config.get("device").str().empty() ? config.get("device").str() : (!plat.default_device.empty() ? plat.default_device : std::string("This device")); }
    int Model::keep() const
    {
        if (config.has("keep"))   // the player chose; 0 is "cloud backups off", which only Carryover's layout has
        {
            const int chosen = static_cast<int>(config.get("keep").num(5));
            return chosen < 1 && !config.get("carryover").boolean(false) ? 5 : chosen;
        }
        // In Carryover's layout the cloud backups are Carryover's own setting (settings.json "backupRetention"; its default is off), so a device behaves as Carryover's apps do:
        // an upload then moves only the changed files, instead of also copying Drive's current save into a backup first.
        if (config.get("carryover").boolean(false))
        {
            const int shared = plat.cloud ? plat.cloud->shared_backup_retention() : -1;
            return shared >= 0 ? shared : 0;
        }
        return 5;
    }

    int Model::safety_copies() const
    {
        const int n = static_cast<int>(config.get("safety_copies").num(5));
        return n < 1 ? 1 : n > 100 ? 100 : n;
    }

    gss::Settings Model::settings() const
    {
        gss::Settings s;
        s.device    = device();
        s.keep      = keep();
        s.safety_copies = config.get("carryover").boolean(false) ? safety_copies() : 0;
        s.device_id = device_id();
        return s;
    }

    void Model::add_activity(const std::string &line)
    {
        if (!plat.files) { return; }
        const double now = plat.clock ? plat.clock->now() : 0;
        std::string text;
        plat.files->read(plat.data_dir, "activity.txt", text);
        text += std::to_string(static_cast<long long>(now)) + "\t" + line + "\n";
        // keep the last 40 lines
        size_t count = 0;
        for (char ch : text) { if (ch == '\n') { ++count; } }
        while (count > 40) { const size_t cut = text.find('\n'); if (cut == std::string::npos) { break; } text.erase(0, cut + 1); --count; }
        plat.files->write(plat.data_dir, "activity.txt", text);
        dirty = true;
        if (plat.announce) { plat.announce(line); }
    }

    std::vector<std::string> Model::activity_lines()
    {
        std::vector<std::string> out;
        std::string text;
        if (!plat.files || !plat.files->read(plat.data_dir, "activity.txt", text)) { return out; }
        const double now = plat.clock ? plat.clock->now() : 0;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) { end = text.size(); }
            const std::string row = text.substr(pos, end - pos);
            pos = end + 1;
            const size_t tab = row.find('\t');
            if (tab == std::string::npos) { continue; }
            out.push_back(ago_text(now, std::atof(row.substr(0, tab).c_str())) + "  " + row.substr(tab + 1));
        }
        std::reverse(out.begin(), out.end());
        return out;
    }

    void Model::add_log(const std::string &line)
    {
        {
            std::lock_guard<std::mutex> lock(logMutex);
            log.push_back(format_time(plat.clock ? plat.clock->now() : 0) + "  " + line);
            if (log.size() > 400) { log.erase(log.begin(), log.begin() + 100); }
            dirty = true;
        }
        if (plat.on_log) { plat.on_log(line); }
    }

    std::vector<std::string> Model::log_copy()
    {
        std::lock_guard<std::mutex> lock(logMutex);
        return log;
    }

    void Model::load()
    {
        std::string text;
        if (plat.files->read(plat.data_dir, "config.json", text)) { gss::Json::parse(text, config); }
        if (!config.is_object()) { config = gss::Json::object(); }
        // Which layout the saves are kept in is decided once. A new install uses Carryover's (this is a Carryover client); an install that
        // already has games set up keeps the layout it has been using, written down so it never changes by itself. More settings can switch it.
        if (!config.has("carryover"))
        {
            bool hasGames = false;
            for (const auto &[key, value] : config.get("games").members()) { (void)key; if (!value.get("root").str().empty()) { hasGames = true; break; } }
            config.set("carryover", !hasGames);
            save_config();
        }
        ensure_device_id();
        apply_cloud_folder();
        const std::string own = plat.data_dir + "/recipes";
        if (std::find(plat.recipe_dirs.begin(), plat.recipe_dirs.end(), own) == plat.recipe_dirs.end()) { plat.recipe_dirs.insert(plat.recipe_dirs.begin(), own); }
        reload_recipes();
    }

    std::string Model::gamedb_root() const
    {
        if (!plat.files) { return {}; }
        for (const std::string &dir : plat.recipe_dirs)
        {
            std::vector<gss::FileEntry> entries;
            if (!plat.files->exists(dir) || !plat.files->list(dir, entries)) { continue; }
            for (const gss::FileEntry &entry : entries) { if (entry.path == "games.tsv") { return dir; } }
        }
        return {};
    }

    void Model::ensure_device_id()
    {
        if (!config.get("carryover").boolean(false) || !device_id().empty() || !plat.files) { return; }
        config.set("device_id", gss::carryover::uuid_from("GameSaveSync device|" + device() + "|" + (plat.clock ? plat.clock->stamp() : std::string("0"))));
        save_config();
    }

    void Model::apply_cloud_folder()
    {
        if (plat.cloud) { plat.cloud->use_carryover_folder(config.get("carryover").boolean(false)); }
    }

    void Model::refresh_config()
    {
        if (!plat.files) { return; }
        std::string text;
        gss::Json fresh;
        if (plat.files->read(plat.data_dir, "config.json", text) && gss::Json::parse(text, fresh) && fresh.is_object()) { config = fresh; }
        apply_cloud_folder();
    }

    void Model::save_config()
    {
        plat.files->write(plat.data_dir, "config.json", config.dump(true));
    }


    namespace
    {
        // How this device starts a game, kept in the device's own config (games.<id>.launch) so it works for a recipe that came with the app too. Written as Carryover writes it.
        gss::Json launch_to_json(const gss::carryover::LaunchConfig &launch)
        {
            gss::Json out = gss::Json::object();
            if (!launch.exe.empty()) { out.set("exe", launch.exe); }
            if (!launch.args.empty()) { out.set("args", launch.args); }
            if (!launch.work_dir.empty()) { out.set("workDir", launch.work_dir); }
            if (!launch.wait_process.empty()) { out.set("waitProcess", launch.wait_process); }
            if (!launch.rom.empty()) { out.set("rom", launch.rom); }
            if (!launch.env.empty())
            {
                gss::Json env = gss::Json::object();
                for (const auto &[key, value] : launch.env) { env.set(key, value); }
                out.set("env", env);
            }
            return out;
        }

        gss::carryover::LaunchConfig launch_from_json(const gss::Json &node)
        {
            gss::carryover::LaunchConfig out;
            out.exe = node.get("exe").str();
            out.args = node.get("args").str();
            out.work_dir = node.get("workDir").str();
            out.wait_process = node.get("waitProcess").str();
            out.rom = node.get("rom").str();
            for (const auto &[key, value] : node.get("env").members()) { out.env[key] = value.str(); }
            return out;
        }
    } // namespace

    bool Model::set_device_launch(const std::string &id, const gss::carryover::LaunchConfig &launch, const std::string &locationId, const std::vector<std::string> &processes)
    {
        if (!plat.files) { return false; }
        gss::Json games_ = config.get("games").is_object() ? config.get("games") : gss::Json::object();
        gss::Json entry  = games_.get(id).is_object() ? games_.get(id) : gss::Json::object();
        if (launch.empty()) { gss::Json kept = gss::Json::object(); for (const auto &[key, value] : entry.members()) { if (key != "launch") { kept.set(key, value); } } entry = kept; }
        else { entry.set("launch", launch_to_json(launch)); }
        if (processes.empty()) { gss::Json kept = gss::Json::object(); for (const auto &[key, value] : entry.members()) { if (key != "processes") { kept.set(key, value); } } entry = kept; }
        else { gss::Json list = gss::Json::array(); for (const std::string &name : processes) { list.push(name); } entry.set("processes", list); }
        if (!locationId.empty() && !entry.has("location")) { entry.set("location", locationId); }
        games_.set(id, entry);
        config.set("games", games_);
        save_config();
        reload_recipes();
        dirty = true;
        return true;
    }

    void Model::remember_status()
    {
        std::string text;
        if (!plat.files || !plat.files->read(plat.data_dir, "status.json", text)) { return; }
        gss::Json doc;
        if (!gss::Json::parse(text, doc) || !doc.get("games").is_object()) { return; }
        for (const auto &entry : doc.get("games").members())
        {
            const GameEntry *game = find(entry.first);
            if (!game || !game->added || !game->supported || status.count(entry.first)) { continue; }
            const std::string &word = entry.second.get("state").str();
            StatusKind kind = StatusKind::Unknown;
            if (word == "in_sync") { kind = StatusKind::InSync; }
            else if (word == "upload_ready") { kind = StatusKind::Upload; }
            else if (word == "download_ready") { kind = StatusKind::Download; }
            else if (word == "no_saves") { kind = StatusKind::Nothing; }
            if (kind == StatusKind::Unknown) { continue; }   // errors, waiting and the like are not worth showing as if still true
            GameStatus &st = status[entry.first];
            st.kind        = kind;
            st.stale       = true;
            st.detail      = entry.second.get("detail").str();
            st.cloud_line  = entry.second.get("cloud").str();
            st.checked_at  = entry.second.get("checked").num();
            st.cloud_device = entry.second.get("last_save_device").str();
            st.cloud_time  = entry.second.get("last_save_time").num();
            st.cloud_by_this_device = entry.second.get("last_save_by_this").boolean();
        }
        dirty = true;
    }

    void Model::reload_recipes()
    {
        games.clear();
        for (const std::string &dir : plat.recipe_dirs)
        {
            std::vector<gss::FileEntry> entries;
            if (!plat.files->exists(dir) || !plat.files->list(dir, entries)) { continue; }
            std::sort(entries.begin(), entries.end(), [](const gss::FileEntry &a, const gss::FileEntry &b) { return a.path < b.path; });
            for (const gss::FileEntry &entry : entries)
            {
                if (entry.path.size() < 6 || entry.path.compare(entry.path.size() - 5, 5, ".json") != 0) { continue; }
                std::string text, error;
                GameEntry game;
                if (!plat.files->read(dir, entry.path, text) || !gss::parse_recipe(text, game.recipe, error)) { continue; }
                // The same game can come from several folders (built in, downloaded): the higher revision wins, the earlier folder on a tie.
                auto same = std::find_if(games.begin(), games.end(), [&](const GameEntry &g) { return g.recipe.id == game.recipe.id; });
                if (same != games.end()) { if (game.recipe.revision > same->recipe.revision) { games.erase(same); } else { continue; } }
                for (const gss::Location *location : game.recipe.for_platform(plat.id))
                {
                    game.location  = location;
                    game.supported = location->kind == "folder";
                    if (game.supported) { break; }
                }
                const gss::Json &saved = config.get("games").get(game.recipe.id);
                if (saved.is_object() && game.location)
                {
                    const gss::Location *chosen = game.recipe.find_location(saved.get("location").str());
                    if (chosen) { game.location = chosen; }
                    game.added = !saved.get("root").str().empty();
                    game.root  = saved.get("root").str();
                    // How this device starts the game, as set here, replaces what the recipe says for the location in use.
                    if (saved.get("launch").is_object() && game.location)
                    {
                        for (gss::Location &location : game.recipe.locations)
                        {
                            if (&location == game.location) { location.launch = launch_from_json(saved.get("launch")); }
                        }
                    }
                    // The program names the game runs as (what the background program watches), as set here, replace the recipe's.
                    if (saved.get("processes").is_array() && game.location)
                    {
                        for (gss::Location &location : game.recipe.locations)
                        {
                            if (&location != game.location) { continue; }
                            location.processes.clear();
                            for (const gss::Json &name : saved.get("processes").items()) { location.processes.push_back(name.str()); }
                        }
                    }
                }
                games.push_back(std::move(game));
            }
        }
        // A renamed game is shown (and registered) under its new name, not the recipe's.
        for (const auto &[id, name] : carryover_names(*this)) { if (GameEntry *game = find(id)) { game->recipe.name = name; } }
        for (const auto &[id, steam] : carryover_steam_ids(*this)) { if (GameEntry *game = find(id)) { game->recipe.store_app_id = steam; } }
        std::sort(games.begin(), games.end(), [](const GameEntry &a, const GameEntry &b) { return gss::name_less(a.recipe.name, b.recipe.name); });
    }

    GameEntry *Model::find(const std::string &id)
    {
        for (GameEntry &game : games) { if (game.recipe.id == id) { return &game; } }
        return nullptr;
    }

    const GameEntry *Model::find(const std::string &id) const
    {
        for (const GameEntry &game : games) { if (game.recipe.id == id) { return &game; } }
        return nullptr;
    }

    void Model::set_root(const std::string &id, const std::string &locationId, const std::string &root)
    {
        gss::Json games_ = config.get("games").is_object() ? config.get("games") : gss::Json::object();
        gss::Json entry  = games_.get(id).is_object() ? games_.get(id) : gss::Json::object();   // keeps how the game is started here
        entry.set("location", locationId).set("root", root);
        games_.set(id, entry);
        config.set("games", games_);
        save_config();
        if (GameEntry *game = find(id)) { game->added = true; game->root = root; if (const gss::Location *l = game->recipe.find_location(locationId)) { game->location = l; } }
        shared_wanted = true;
        dirty = true;
    }

    void Model::remove_game(const std::string &id)
    {
        gss::Json kept = gss::Json::object();
        for (const auto &[key, value] : config.get("games").members()) { if (key != id) { kept.set(key, value); } }
        config.set("games", kept);
        save_config();
        if (GameEntry *game = find(id)) { game->added = false; game->root.clear(); }
        status.erase(id);
        if (plat.files) { plat.files->remove(plat.data_dir, "held-" + id + ".txt"); }   // added again later, it starts clean
        shared_wanted = true;
        dirty = true;
    }

    std::string size_text(uint64_t bytes)
    {
        char buffer[32];
        if (bytes < 1024) { std::snprintf(buffer, sizeof(buffer), "%llu bytes", static_cast<unsigned long long>(bytes)); }
        else if (bytes < 1024 * 1024) { std::snprintf(buffer, sizeof(buffer), "%.1f KB", static_cast<double>(bytes) / 1024.0); }
        else { std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0)); }
        return buffer;
    }

    std::string ago_text(double now, double then)
    {
        const double d = now - then;
        if (then <= 0) { return "never"; }
        if (d < 45) { return "just now"; }
        if (d < 90) { return "1 min ago"; }
        if (d < 3600) { return std::to_string(static_cast<int>(d / 60 + 0.5)) + " min ago"; }
        if (d < 86400) { return std::to_string(static_cast<int>(d / 3600 + 0.5)) + " h ago"; }
        return format_time(then);
    }

    std::string last_save_text(const GameStatus &status, double now)
    {
        if (status.cloud_device.empty() || status.cloud_time <= 0) { return {}; }
        const std::string when = format_time(status.cloud_time) + " (" + ago_text(now, status.cloud_time) + ")";
        // Made here: it is on Drive (uploaded). Made elsewhere: it has been brought here from that device.
        if (status.cloud_by_this_device) { return "this device, " + when + " - uploaded to Drive"; }
        return status.cloud_device + ", " + when + " - on this device";
    }

    namespace
    {
        // "Drive has a save from Switch, 14 Nov, 3 files (Crab's tank, level 3)" -> the part in brackets, and the device name.
        std::string bracket_of(const std::string &line)
        {
            const size_t a = line.rfind('('), b = line.rfind(')');
            return a != std::string::npos && b != std::string::npos && b > a ? line.substr(a + 1, b - a - 1) : std::string();
        }
        // "Drive has a save from Switch, 14 Nov 20:02, 3 files (...)" -> "14 Nov 20:02"
        std::string when_of(const std::string &line)
        {
            const size_t a = line.find("from ");
            if (a == std::string::npos) { return {}; }
            const size_t first = line.find(", ", a);
            if (first == std::string::npos) { return {}; }
            const size_t second = line.find(", ", first + 2);
            return second == std::string::npos ? std::string() : line.substr(first + 2, second - first - 2);
        }
        std::string device_of(const std::string &line)
        {
            const size_t a = line.find("from ");
            if (a == std::string::npos) { return {}; }
            const size_t b = line.find(',', a);
            return line.substr(a + 5, b == std::string::npos ? std::string::npos : b - a - 5);
        }
    } // namespace

    std::string game_line(const GameStatus &st, double now)
    {
        const std::string progress = bracket_of(st.cloud_line);
        switch (st.kind)
        {
            case StatusKind::InSync:
            {
                std::string line;
                const std::string last = last_save_text(st, now);
                line = last.empty() ? "Last save: not known yet" : "Last save: " + last;
                if (st.checked_at > 0) { line += "  -  checked " + ago_text(now, st.checked_at); }
                if (!progress.empty()) { line += "  -  " + progress; }
                return line;
            }
            case StatusKind::Upload: return "Changes on this device are not backed up yet";
            case StatusKind::Download:
            {
                const std::string from = device_of(st.cloud_line);
                const std::string when = when_of(st.cloud_line);
                return from.empty() ? "A newer save is on Drive, not here yet" : "A newer save from " + from + (when.empty() ? "" : " (" + when + ")") + " is on Drive, not here yet";
            }
            case StatusKind::Conflict: return "Both changed - open to choose which save to keep";
            case StatusKind::Waiting: return "Waiting for the game to close, then it syncs";
            case StatusKind::NeedsSignIn: return "Sign in to keep this game in step";
            case StatusKind::Error: return st.detail.empty() ? "Something went wrong - open for details" : st.detail;
            case StatusKind::Nothing: return "No saves on this device yet";
            case StatusKind::Checking: case StatusKind::Syncing: return "Checking this game...";
            case StatusKind::Unsupported: return "Not supported on this device yet";
            case StatusKind::Offline: return "Can't reach Drive right now - it will try again by itself";
            default: return "Not checked yet";
        }
    }

    ScreenLine line_for_screen(const std::string &message, int usableWidth, int maxFont, int minFont)
    {
        std::string text = message;
        const size_t open = text.rfind(" (");
        if (open != std::string::npos && open > 0 && !text.empty() && text.back() == ')') { text.erase(open); }
        // Characters are counted as UTF-8 code points; the font is about 0.6 of its size wide per character.
        auto length = [](const std::string &t) { size_t n = 0; for (unsigned char c : t) { if ((c & 0xC0) != 0x80) { ++n; } } return n; };
        const size_t most = static_cast<size_t>(usableWidth / (0.6 * minFont));
        if (length(text) > most)
        {
            size_t keep = 0, bytes = 0;
            while (bytes < text.size() && keep < most - 3) { ++bytes; while (bytes < text.size() && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) { ++bytes; } ++keep; }
            text = text.substr(0, bytes) + "...";
        }
        const double chars = static_cast<double>(length(text) ? length(text) : 1);
        int size = static_cast<int>(usableWidth / (0.6 * chars));
        if (size > maxFont) { size = maxFont; }
        if (size < minFont) { size = minFont; }
        return {text, size};
    }

    std::string background_summary(const std::string &statusJson, const std::string &aliveText, double now)
    {
        const double alive = std::atof(aliveText.c_str());
        if (alive <= 0 || now - alive > 120) { return {}; }
        gss::Json doc;
        double latest = 0;
        std::string problem;
        if (gss::Json::parse(statusJson, doc) && doc.is_object())
        {
            const gss::Json &games = doc.get("games");
            for (const auto &member : games.members())
            {
                const gss::Json &g = member.second;
                latest = std::max(latest, g.get("checked").num(0));
                if (problem.empty() && g.get("state").str() == "error") { problem = g.get("name").str() + " has a problem"; }
                if (problem.empty() && g.get("state").str() == "needs_sign_in") { problem = "sign in to Google Drive again"; }
            }
        }
        std::string line = "Background sync is running";
        if (latest > 0) { line += " - last checked " + ago_text(now, latest); }
        if (!problem.empty()) { line += " - " + problem; }
        return line;
    }

    bool sign_in_expired(const Model &model)
    {
        for (const GameEntry &g : model.games)
        {
            if (!g.added) { continue; }
            const auto it = model.status.find(g.recipe.id);
            if (it != model.status.end() && it->second.kind == StatusKind::NeedsSignIn) { return true; }
        }
        return false;
    }

    Readiness make_readiness(const Model &model, double now, bool autoOn, double lastChecked)
    {
        Readiness r;
        std::vector<const GameEntry *> added;
        for (const GameEntry &g : model.games) { if (g.added) { added.push_back(&g); } }
        if (added.empty()) { return r; }
        auto statusOf = [&](const GameEntry *g) { auto it = model.status.find(g->recipe.id); return it == model.status.end() ? StatusKind::Unknown : it->second.kind; };
        if (model.update.required)
        {
            r.kind = Ready::Attention; r.headline = "Update needed before syncing";
            r.detail = "This version is too old to keep your saves safe. " + std::string(model.update.has_program ? "Open Settings > Updates to install it." : "Install the newest version.");
            return r;
        }
        if (!autoOn)
        {
            r.kind = Ready::Paused; r.headline = "Automatic sync is paused";
            r.detail = "Saves will not update by themselves. Turn it on in Settings, or press Sync now.";
            return r;
        }
        for (const GameEntry *g : added)
        {
            const StatusKind k = statusOf(g);
            if (k == StatusKind::Conflict) { r.kind = Ready::Attention; r.headline = g->recipe.name + " needs you"; r.detail = "This device and Drive both changed. Open the game to choose which save to keep; the other one is kept safe on Drive."; return r; }
            if (k == StatusKind::Offline) { r.kind = Ready::Paused; r.headline = "Can't reach Google Drive right now"; r.detail = "Your saves stay on this device. It will try again by itself."; return r; }
            if (k == StatusKind::NeedsSignIn) { r.kind = Ready::Attention; r.headline = "Sign in to keep your saves in step"; r.detail = "Nothing syncs until you are signed in."; return r; }
            if (k == StatusKind::Error)
            {
                const auto it = model.status.find(g->recipe.id);
                r.kind = Ready::Attention; r.headline = g->recipe.name + " has a problem";
                r.detail = it != model.status.end() && !it->second.detail.empty() ? it->second.detail : "Open the game for details."; return r;
            }
        }
        std::string waiting, download;
        bool busy = false, upload = false;
        for (const GameEntry *g : added)
        {
            const StatusKind k = statusOf(g);
            if (k == StatusKind::Waiting && waiting.empty()) { waiting = g->recipe.name; }
            if (k == StatusKind::Download && download.empty()) { download = g->recipe.name; }
            if (k == StatusKind::Upload) { upload = true; }
            if (k == StatusKind::Syncing || k == StatusKind::Checking || k == StatusKind::Unknown) { busy = true; }
        }
        if (!waiting.empty()) { r.kind = Ready::Catching; r.headline = "Waiting for " + waiting + " to close"; r.detail = "Its save is in use while the game runs. It syncs as soon as you quit."; return r; }
        if (!download.empty()) { r.kind = Ready::Catching; r.headline = "A newer save of " + download + " is on Drive"; r.detail = "It is not on this device yet; wait before you play. Syncing now."; return r; }
        if (upload) { r.kind = Ready::Catching; r.headline = "Backing up your latest changes"; r.detail = "Your newest save is only on this device until this finishes."; return r; }
        if (busy) { r.kind = Ready::Catching; r.headline = "Checking your saves..."; r.detail = "Wait a moment before you play."; return r; }
        r.kind = Ready::Ready;
        // No "all good" slogan: the banner states the fact that matters, where and when the last save was made.
        const GameEntry *lastGame = nullptr;
        const GameStatus *lastStatus = nullptr;
        for (const GameEntry *g : added)
        {
            const auto it = model.status.find(g->recipe.id);
            if (it == model.status.end() || it->second.cloud_time <= 0) { continue; }
            if (!lastStatus || it->second.cloud_time > lastStatus->cloud_time) { lastGame = g; lastStatus = &it->second; }
        }
        if (lastGame)
        {
            r.headline = lastStatus->cloud_by_this_device ? "Last save: " + lastGame->recipe.name + ", made here and uploaded" : "Last save: " + lastGame->recipe.name + ", from " + lastStatus->cloud_device;
            r.detail = format_time(lastStatus->cloud_time) + " (" + ago_text(now, lastStatus->cloud_time) + ")" + (lastChecked > 0 ? "   |   checked " + ago_text(now, lastChecked) : std::string());
        }
        else
        {
            r.headline = "Saves are being kept in step";
            r.detail = lastChecked > 0 ? "Checked " + ago_text(now, lastChecked) + ". No save has been made yet." : "No save has been checked yet.";
        }
        return r;
    }

    std::string run_selftest(Model &model, double lastChecked)
    {
        std::vector<SelfCheck> results;
        auto add = [&](const std::string &name, bool ok, const std::string &note = std::string()) { results.push_back({name, ok, note}); };
        const double now = model.plat.clock ? model.plat.clock->now() : 0;

        // 1. the data folder works (settings, status, activity and the sign-in all live there)
        {
            const bool wrote = model.plat.files && model.plat.files->write(model.plat.data_dir, "selftest.tmp", "x");
            std::string back;
            const bool read = wrote && model.plat.files->read(model.plat.data_dir, "selftest.tmp", back) && back == "x";
            if (model.plat.files) { model.plat.files->remove(model.plat.data_dir, "selftest.tmp"); }
            add("Data folder can be written and read", read, read ? model.plat.data_dir : "could not write " + model.plat.data_dir);
        }
        // 2. the clock (a wrong date makes every secure connection fail)
        add("Clock looks right", now > 1735689600 /* 1 Jan 2025 */, format_time(now) + (model.clock_warning.empty() ? "" : "  -  " + model.clock_warning));
        // 3. Google Drive: set up, signed in, and the sign-in still accepted
        {
            std::string problem;
            const bool ready = model.plat.cloud && model.plat.cloud->ready(problem);
            add("Google Drive is set up", ready, ready ? "" : problem);
            const bool in = ready && model.plat.cloud->signed_in();
            add("Signed in to Google Drive", in, in ? "" : "open the app and sign in");
            if (in)
            {
                std::string openProblem;
                auto cloud = model.open_cloud(openProblem);
                if (!cloud) { add("Drive answers", false, openProblem); }
                else
                {
                    std::vector<gss::CloudEntry> entries;
                    const gss::Result r = cloud->list("", entries);
                    const bool expired = model.plat.cloud->needs_sign_in(*cloud);
                    add("Drive answers and accepts the sign-in", r != gss::Result::Error,
                        r != gss::Result::Error ? std::to_string(entries.size()) + " items at the top level"
                                                : expired ? "the sign-in has expired: sign in again (a Google app in Testing mode expires logins after 7 days)" : cloud->last_error());
                }
            }
        }
        // 3b. saves kept in Carryover's layout: each game registered in the shared library, and which group it is in (what a Switch and a handheld must agree on)
        if (carryover_enabled(model))
        {
            add("Carryover's layout is on", !model.device_id().empty(), model.device_id().empty() ? "this device has no id yet: turn it off and on again in More settings" : "device " + model.device_id().substr(0, 8));
            if (model.plat.cloud)
            {
                const bool all = model.plat.cloud->sees_all_files();
                const std::string source = model.plat.cloud->login_source();
                add("Google login can see Carryover's files", all, all ? (source.empty() ? std::string() : source) : source + " only sees what this app made: copy Carryover's rclone.conf and settings.json to this device");
                if (!model.plat.cloud->login_note().empty()) { add("Carryover's login was used", false, model.plat.cloud->login_note()); }
            }
            for (const GameEntry &g : model.games)
            {
                if (!g.added) { continue; }
                GameJob job = make_game_job(model, g);
                std::string reason;
                const bool bound = carryover_prepare(model, job, nullptr, reason) && job.binding;
                add(g.recipe.name + ": registered in the shared library", bound, bound ? "group " + job.binding->group + ", cloud folder " + job.binding->key.substr(0, 8) : reason + " (the first sync registers it)");
            }
        }
        // 4. each added game: is its save place found, and does it hold files
        for (const GameEntry &g : model.games)
        {
            if (!g.added) { continue; }
            std::vector<gss::FileEntry> files;
            const bool listed = model.plat.files && model.plat.files->list(g.root, files);
            add(g.recipe.name + ": save place found", listed, listed ? std::to_string(files.size()) + " entries in " + short_path(g.root, 50) : "cannot read " + g.root);
        }
        // 5. what this platform can check for itself
        if (model.plat.selftest) { for (const SelfCheck &r : model.plat.selftest()) { results.push_back(r); } }

        int bad = 0;
        for (const SelfCheck &r : results) { if (!r.ok) { ++bad; } }
        std::string out = "GameSaveSync self-check\n";
        out += "version " + model.plat.version + ", platform " + model.plat.id + (model.plat.role.empty() ? "" : ", role " + model.plat.role) + ", device \"" + model.device() + "\"\n";
        out += "time " + format_time(now) + ", last sync check " + (lastChecked > 0 ? ago_text(now, lastChecked) : std::string("never")) + "\n";
        out += std::to_string(results.size() - static_cast<size_t>(bad)) + " passed, " + std::to_string(bad) + " need attention\n\n";
        for (const SelfCheck &r : results) { out += std::string(r.ok ? "PASS  " : "FAIL  ") + r.name + (r.note.empty() ? "" : "  -  " + r.note) + "\n"; }
        if (model.plat.files) { model.plat.files->write(model.plat.data_dir, "selftest.txt", out); }
        return out;
    }

    std::string make_diagnostics(Model &model, const std::string &mode, double lastChecked, bool otherBusy)
    {
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        std::string out = "GameSaveSync diagnostics\n";
        out += "version " + model.plat.version + ", platform " + model.plat.id + (model.plat.role.empty() ? "" : ", role " + model.plat.role) + "\n";
        out += "device \"" + model.device() + "\", mode " + mode + ", automatic sync " + (model.config.get("auto").is_null() || model.config.get("auto").boolean(true) ? "on" : "paused") + "\n";
        out += "time " + format_time(now) + ", last checked " + (lastChecked > 0 ? format_time(lastChecked) : std::string("never")) + "\n";
        if (!model.clock_warning.empty()) { out += "CLOCK WARNING: " + model.clock_warning + "\n"; }
        if (otherBusy) { out += "the other half (app or job) is using the saves right now\n"; }
        const std::string paused = model.config.get("paused_reason").str();
        if (!paused.empty()) { out += "paused: " + paused + "\n"; }
        out += "data folder " + model.plat.data_dir + "\n\ngames\n";
        for (const GameEntry &g : model.games)
        {
            out += "  " + g.recipe.id + (g.added ? "" : " (not added)");
            if (g.location) { out += ", location " + g.location->id + " [" + g.location->status + "]"; }
            if (g.added) { out += ", root " + g.root; }
            out += "\n";
            if (g.location && !g.location->status_note.empty()) { out += "      recipe note: " + g.location->status_note + "\n"; }
            auto st = model.status.find(g.recipe.id);
            if (st != model.status.end()) { out += "      " + status_word(st->second.kind) + (st->second.detail.empty() ? "" : ": " + st->second.detail) + "\n"; }
        }
        out += "\nrecent log\n";
        const std::vector<std::string> log = model.log_copy();
        for (size_t i = log.size() > 150 ? log.size() - 150 : 0; i < log.size(); ++i) { out += "  " + log[i] + "\n"; }
        return out;
    }
} // namespace gssui
