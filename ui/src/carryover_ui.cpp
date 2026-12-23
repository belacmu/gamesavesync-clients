#include "carryover_ui.hpp"
#include "play.hpp"

#include "gss/carryover_library.hpp"
#include "gss/gamedb.hpp"
#include "gss/util.hpp"
#include "model.hpp"
#include "nav.hpp"

#include <algorithm>
#include <functional>
#include <mutex>
#include <cctype>
#include <set>

namespace gssui
{
    namespace
    {
        std::mutex g_mutex;   // carryover.json is written by whichever worker binds a game first

        constexpr double REFRESH_SECONDS = 6 * 3600;   // how long a stored binding is trusted before the library is looked at again (its filters may have changed)

        gss::Json load_file(const Model &model)
        {
            std::string text;
            gss::Json json;
            if (model.plat.files && model.plat.files->read(model.plat.data_dir, "carryover.json", text) && gss::Json::parse(text, json) && json.is_object()) { return json; }
            return gss::Json::object();
        }

        void save_file(const Model &model, const gss::Json &json) { if (model.plat.files) { model.plat.files->write(model.plat.data_dir, "carryover.json", json.dump(true)); } }

        std::vector<std::string> strings_of(const gss::Json &array)
        {
            std::vector<std::string> out;
            for (const gss::Json &item : array.items()) { if (item.is_string()) { out.push_back(item.str()); } }
            return out;
        }

        gss::Json strings_json(const std::vector<std::string> &values)
        {
            gss::Json array = gss::Json::array();
            for (const std::string &v : values) { array.push(v); }
            return array;
        }

        const char *group_name(gss::carryover::Group group) { return group == gss::carryover::Group::PcCompatible ? "pc" : "emulation"; }

        /// What Carryover calls this device's operating system.
        std::string os_of(const Model &model)
        {
            const std::string &id = model.plat.id;
            if (id == "mac") { return "darwin"; }
            if (id == "windows") { return "windows"; }
            if (id == "switch") { return ""; }
            return "linux";   // a handheld's own system, or a Linux desktop
        }
    } // namespace

    bool carryover_enabled(const Model &model) { return model.config.get("carryover").boolean(false); }

    void set_carryover_enabled(Model &model, bool on)
    {
        model.refresh_config();
        model.config.set("carryover", on);
        model.save_config();
        model.ensure_device_id();
        model.apply_cloud_folder();
        model.dirty = true;
        model.revision++;
    }

    std::string carryover_group_choice(const Model &model, const std::string &gameId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return load_file(model).get("games").get(gameId).get("choice").str();
    }

    void carryover_set_group_choice(Model &model, const std::string &gameId, const std::string &group)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
        gss::Json entry = games.get(gameId).is_object() ? games.get(gameId) : gss::Json::object();
        entry.set("choice", group);
        games.set(gameId, entry);
        file.set("games", games);
        save_file(model, file);
        model.dirty = true;
        model.revision++;
    }

    std::string carryover_game_for_key(const Model &model, const std::string &key)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const gss::Json file = load_file(model);   // kept: the loop below looks into it
        for (const auto &[id, entry] : file.get("games").members()) { if (entry.get("key").str() == key) { return id; } }
        return {};
    }

    namespace
    {
        const char *const OWN_LIBRARY = "library.json";                    // in the data folder, while this device does not share its library
        const char *const OWN_LIBRARY_DAMAGED = "library-damaged.json";    // one that could not be understood when sharing was turned on again

        // The recipe is another library game's from now on: what was stored for the one before (its cloud folder, save slot and other folders) must not be used for it.
        void forget_other_binding(gss::Json &entry, const std::string &libraryId)
        {
            const std::string before = entry.get("game_id").str();
            if (before.empty() || before == libraryId) { return; }
            for (const char *field : {"key", "slot", "group", "game_id", "bound_at", "include", "exclude", "more", "name", "steam", "link_emulator_name"}) { entry.remove(field); }
        }
    } // namespace

    bool carryover_library_choices(Model &model, gss::Cloud &cloud, const std::set<std::string> &added, std::vector<LibraryChoice> &out, std::string &error, gss::carryover::Library *read)
    {
        out.clear();
        gss::carryover::Library library;
        if (!gss::carryover::read_library(cloud, library, error)) { return false; }
        if (read) { *read = library; }
        std::set<std::string> mine;   // games a recipe here is already linked or bound to
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const gss::Json file = load_file(model);
            for (const auto &[id, entry] : file.get("games").members())
            {
                if (!added.count(id)) { continue; }   // picked once and left, or no longer synced here
                mine.insert(entry.get("game_id").str()); mine.insert(entry.get("link_game_id").str());
            }
        }
        for (const gss::carryover::GameInfo &game : library.games())
        {
            if (mine.count(game.id)) { continue; }   // one this device has settings for but no longer lists (restored, taken over, stopped) is offered too: Carryover lists them all
            auto where_of = [&](const std::string &emulatorId)
            {
                const std::vector<std::string> names = library.setup_devices(game.id, emulatorId);
                std::string text;
                for (const std::string &n : names) { if (n != model.device()) { text += (text.empty() ? "" : ", ") + n; } }
                return text.empty() ? std::string("Not set up on any other device") : "Set up on " + text;
            };
            auto filters = [](const std::vector<gss::carryover::SlotInfo> &slots, LibraryChoice &row)
            {
                if (!slots.empty()) { row.include = slots[0].include; row.exclude = slots[0].exclude; }
            };
            // On a console a PC game from the library is a homebrew program (a port): it joins the same save, from a folder on the SD card.
            if (!game.slots.empty() || game.profiles.empty())
            {
                LibraryChoice row;
                row.game_id = game.id; row.name = game.name; row.store_app_id = game.store_app_id; row.where = where_of("");
                filters(game.slots, row);
                out.push_back(std::move(row));
            }
            for (const gss::carryover::ProfileInfo &profile : game.profiles)
            {
                gss::carryover::EmulatorInfo emulator;
                if (!library.emulator_by_id(profile.emulator_id, emulator)) { continue; }
                // On a Switch the only profile that is its own is the console's: an emulator (Eden) runs on other devices.
                if (model.plat.id == "switch" && std::find(emulator.platforms.begin(), emulator.platforms.end(), "switch") == emulator.platforms.end()) { continue; }
                // An emulator that only runs on some systems (the console's own profile) is offered only where it can be.
                if (!emulator.platforms.empty() && std::find(emulator.platforms.begin(), emulator.platforms.end(), model.plat.id) == emulator.platforms.end()
                    && std::find(emulator.platforms.begin(), emulator.platforms.end(), os_of(model)) == emulator.platforms.end()) { continue; }
                LibraryChoice row;
                row.game_id = game.id; row.name = game.name; row.store_app_id = game.store_app_id;
                row.emulator_id = emulator.id; row.emulator_name = emulator.name; row.where = where_of(emulator.id);
                filters(profile.slots, row);
                out.push_back(std::move(row));
            }
        }
        std::sort(out.begin(), out.end(), [](const LibraryChoice &a, const LibraryChoice &b)
        {
            const std::string x = gss::normalize_title(a.name), y = gss::normalize_title(b.name);
            return x != y ? x < y : a.emulator_name < b.emulator_name;
        });
        return true;
    }

    std::string carryover_recipe_for(Model &model, const LibraryChoice &choice, std::string &error)
    {
        const std::string wanted = gss::normalize_title(choice.name);
        std::string id;
        // a recipe already here for this game and this device's platform (by store id, then by name): its transforms, launch settings and process names come along
        for (const GameEntry &g : model.games)
        {
            if (g.added || !g.location || !g.supported) { continue; }
            const bool same = (!choice.store_app_id.empty() && g.recipe.store_app_id == choice.store_app_id) || gss::normalize_title(g.recipe.name) == wanted;
            if (same) { id = g.recipe.id; break; }
        }
        if (id.empty())
        {
            id = gss::slug(choice.name);
            if (id == "device") { id = "game"; }
            if (model.find(id)) { id += "-" + model.plat.id; }   // a recipe of that name that does not cover this platform: ours sits beside it
            if (model.find(id)) { id += "-library"; }
            if (!model.find(id))
            {
                gss::Json paths = gss::Json::array(), include = gss::Json::array(), exclude = gss::Json::array();
                // suggested save folders from the game database, when it knows the game
                gss::DbGame known;
                const std::string root = model.gamedb_root();
                if (!root.empty() && gss::find_in_file(*model.plat.files, root, "games.tsv", choice.store_app_id, choice.name, known))
                {
                    gss::DbEnv env;
                    env.home = model.plat.home_dir;
                    env.search_roots = model.plat.save_search_roots;
                    for (const gss::SaveSpot &spot : gss::save_spots(*model.plat.files, known, env, 6)) { paths.push(spot.folder); }
                }
                if (choice.include.empty()) { include.push("*"); } else { for (const std::string &p : choice.include) { include.push(p); } }
                for (const std::string &p : choice.exclude) { exclude.push(p); }
                gss::Json loc = gss::Json::object(), locations = gss::Json::array(), recipe = gss::Json::object();
                loc.set("id", "lib-" + model.plat.id).set("platform", model.plat.id).set("group", choice.emulator_id.empty() ? "pc" : "emulation")
                   .set("app", "From your shared library").set("paths", paths).set("include", include).set("exclude", exclude)
                   .set("status", "guess").set("status_note", "Made from your shared library; check that it is the right folder.");
                if (!choice.emulator_name.empty()) { loc.set("emulator", choice.emulator_name); }
                locations.push(loc);
                recipe.set("schema", 1).set("id", id).set("name", choice.name).set("locations", locations)
                      .set("notes", "Made on this device from your shared library. Every file in the folder that matches is synced.");
                if (!choice.store_app_id.empty()) { gss::Json links = gss::Json::object(); links.set("steam", std::strtoll(choice.store_app_id.c_str(), nullptr, 10)); recipe.set("links", links); }
                if (!model.plat.files->write(model.plat.data_dir, "recipes/" + id + ".json", recipe.dump(true))) { error = "could not save the game's recipe"; return {}; }
                model.reload_recipes();
            }
        }
        if (!model.find(id) || !model.find(id)->supported) { error = "The game's recipe could not be used on this device."; return {}; }
        // Remember which library game this is, and how it is kept, so the first sync joins exactly it (see carryover_prepare).
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            gss::Json file = load_file(model);
            gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
            gss::Json entry = games.get(id).is_object() ? games.get(id) : gss::Json::object();
            forget_other_binding(entry, choice.game_id);
            entry.set("link_game_id", choice.game_id).set("choice", choice.emulator_id.empty() ? "pc" : "emulation");
            if (choice.emulator_name.empty()) { entry.remove("link_emulator_name"); } else { entry.set("link_emulator_name", choice.emulator_name); }
            games.set(id, entry);
            file.set("games", games);
            save_file(model, file);
        }
        model.dirty = true;
        return id;
    }

    void carryover_link_game(Model &model, const std::string &recipeId, const std::string &libraryId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
        gss::Json entry = games.get(recipeId).is_object() ? games.get(recipeId) : gss::Json::object();
        forget_other_binding(entry, libraryId);
        entry.set("link_game_id", libraryId);
        games.set(recipeId, entry);
        file.set("games", games);
        save_file(model, file);
    }

    namespace
    {
        std::vector<std::string> path_parts(const std::string &path)
        {
            std::vector<std::string> parts;
            std::string part;
            for (const char c : path)
            {
                if (c == '/' || c == '\\') { if (!part.empty()) { parts.push_back(part); } part.clear(); }
                else { part += c; }
            }
            if (!part.empty()) { parts.push_back(part); }
            return parts;
        }
        std::string lowered(std::string s) { for (char &c : s) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); } return s; }
    } // namespace

    std::string folder_name(const std::string &path)
    {
        if (path.compare(0, 7, "nxsave:") == 0) { return {}; }
        const std::vector<std::string> parts = path_parts(path);
        return parts.empty() ? std::string() : parts.back();
    }

    std::string folder_tail(const std::string &path, int parts)
    {
        if (path.compare(0, 7, "nxsave:") == 0) { return "the console's own save data"; }
        const std::vector<std::string> all = path_parts(path);
        if (all.empty()) { return path; }
        const size_t from = all.size() > static_cast<size_t>(parts) ? all.size() - static_cast<size_t>(parts) : 0;
        std::string out = from > 0 ? ".../" : path[0] == '/' ? "/" : "";
        for (size_t i = from; i < all.size(); ++i) { out += (i > from ? "/" : "") + all[i]; }
        return out;
    }

    std::string same_folder_as(const std::vector<gss::carryover::Elsewhere> &others, const std::string &path)
    {
        const std::string name = lowered(folder_name(path));
        std::string devices;
        if (name.empty()) { return devices; }
        for (const gss::carryover::Elsewhere &other : others)
        {
            if (lowered(folder_name(other.path)) != name || devices.find(other.device) != std::string::npos) { continue; }
            devices += (devices.empty() ? "" : ", ") + other.device;
        }
        return devices;
    }

    namespace
    {
        std::string letters(const std::string &s)
        {
            std::string out;
            for (const char c : s) { if (std::isalnum(static_cast<unsigned char>(c))) { out += static_cast<char>(std::tolower(static_cast<unsigned char>(c))); } }
            return out;
        }
        // "insaniquarium" for "Insaniquarium Deluxe", "stardewvalleymainline" for "Stardew Valley": one name begins the other, and it is long enough to mean something.
        bool names_the_game(const std::string &folder, const std::vector<std::string> &names)
        {
            const std::string f = letters(folder);
            for (const std::string &n : names)
            {
                const size_t shorter = std::min(f.size(), n.size());
                if (shorter >= 5 && f.compare(0, shorter, n, 0, shorter) == 0) { return true; }
            }
            return false;
        }
    } // namespace

    std::vector<std::string> find_same_folders(Model &model, const GameEntry &game, const std::vector<gss::carryover::Elsewhere> &others)
    {
        std::vector<std::string> found;
        if (!model.plat.files || others.empty()) { return found; }
        std::set<std::string> wanted;
        for (const gss::carryover::Elsewhere &other : others) { const std::string n = lowered(folder_name(other.path)); if (!n.empty()) { wanted.insert(n); } }
        if (wanted.empty()) { return found; }
        const std::vector<std::string> names{letters(game.recipe.name), letters(game.recipe.id)};
        int budget = 300;   // folders listed at most: this runs on a handheld's SD card
        auto children = [&](const std::string &dir, std::vector<gss::DirEntry> &out) { return budget-- > 0 && model.plat.files->children(dir, out); };
        // The game's own folder(s): under the places ports keep their data, and on the way to any suggested folder.
        std::vector<std::string> homes;
        auto home = [&](const std::string &dir) { if (std::find(homes.begin(), homes.end(), dir) == homes.end() && homes.size() < 6) { homes.push_back(dir); } };
        for (const std::string &root : model.plat.save_search_roots)
        {
            std::vector<gss::DirEntry> kids;
            if (!model.plat.files->exists(root) || !children(root, kids)) { continue; }
            for (const gss::DirEntry &k : kids) { if (k.is_dir && names_the_game(k.name, names)) { home(root + (root.back() == '/' ? "" : "/") + k.name); } }
        }
        for (const gss::Location *location : game.recipe.for_platform(model.plat.id))
        {
            for (const std::string &path : location->paths)
            {
                if (path.compare(0, 7, "nxsave:") == 0) { continue; }
                for (size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1))
                {
                    const size_t before = path.rfind('/', at - 1);
                    const std::string part = path.substr(before == std::string::npos ? 0 : before + 1, at - (before == std::string::npos ? 0 : before + 1));
                    if (names_the_game(part, names) && model.plat.files->exists(path.substr(0, at))) { home(path.substr(0, at)); break; }
                }
            }
        }
        std::vector<std::pair<std::string, int>> queue;
        for (const std::string &dir : homes) { queue.push_back({dir, 0}); }
        for (size_t i = 0; i < queue.size() && found.size() < 8; ++i)
        {
            const std::string dir = queue[i].first;
            const int depth = queue[i].second;
            std::vector<gss::DirEntry> kids;
            if (!children(dir, kids)) { continue; }
            for (const gss::DirEntry &k : kids)
            {
                if (!k.is_dir || k.name.empty() || k.name[0] == '.') { continue; }
                const std::string path = dir + "/" + k.name;
                if (wanted.count(lowered(k.name)) && std::find(found.begin(), found.end(), path) == found.end()) { found.push_back(path); }
                if (depth < 4) { queue.push_back({path, depth + 1}); }
            }
        }
        return found;
    }

    int save_files_in(Model &model, const std::string &root, const std::vector<std::string> &include, const std::vector<std::string> &exclude)
    {
        std::vector<gss::FileEntry> files;
        if (!model.plat.files || !model.plat.files->exists(root) || !model.plat.files->list(root, files)) { return 0; }
        int count = 0;
        for (const gss::FileEntry &file : files) { if ((include.empty() || gss::matches_any(include, file.path)) && !gss::matches_any(exclude, file.path)) { ++count; } }
        return count;
    }

    std::set<std::string> added_games(const Model &model)
    {
        std::set<std::string> out;
        for (const GameEntry &g : model.games) { if (g.added) { out.insert(g.recipe.id); } }
        return out;
    }

    std::string carryover_cloud_note(Model &model, gss::Cloud &cloud, const gss::Recipe &recipe, std::vector<gss::carryover::Elsewhere> *others)
    {
        gss::carryover::Library library;
        std::string error;
        if (!gss::carryover::read_library(cloud, library, error)) { return "Your shared library could not be read right now (" + error + "). You can still add the game."; }
        std::string linked, emulator;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const gss::Json entry = load_file(model).get("games").get(recipe.id);
            linked   = entry.get("link_game_id").str();
            emulator = entry.get("link_emulator_name").str();
        }
        gss::carryover::GameInfo game;
        const bool found = !linked.empty() ? (library.game(linked, game) && !game.deleted) : library.find_game(recipe.store_app_id, recipe.name, game);
        if (!found) { return "This game is not in your shared library yet. Adding it here puts it there and starts its saves on Drive."; }
        gss::carryover::EmulatorInfo known;
        const std::string emulatorId = !emulator.empty() && library.find_emulator("", emulator, known) ? known.id : std::string();
        if (others) { *others = library.folders_elsewhere(game.id, model.device_id()); }
        std::string text = "Your shared library has this game";
        const std::vector<std::string> names = library.setup_devices(game.id, emulatorId);
        if (!names.empty()) { text += ", set up on "; for (size_t i = 0; i < names.size(); ++i) { text += (i ? ", " : "") + names[i]; } }
        std::string manifestText;
        gss::carryover::Manifest manifest;
        if (cloud.read("games/" + library.cloud_key(game.id, emulatorId) + "/manifest.json", manifestText) == gss::Result::Ok && gss::carryover::parse_manifest(manifestText, manifest))
        {
            text += ". The newest save is from " + (manifest.device_name.empty() ? manifest.device : manifest.device_name) + ", " + format_time(gss::carryover::parse_time(manifest.time)) + ", " + std::to_string(manifest.files.size()) + " files";
        }
        return text + ". Adding it here links this device to it.";
    }

    std::string game_kind_text(const Model &model, const GameEntry &game)
    {
        if (!game.location) { return {}; }
        const gss::Location &location = *game.location;
        const std::string choice = carryover_group_choice(model, game.recipe.id);
        const gss::carryover::Group group = choice == "pc" ? gss::carryover::Group::PcCompatible : choice == "emulation" ? gss::carryover::Group::Emulation : gss::carryover::group_for(location);
        const bool pc = group == gss::carryover::Group::PcCompatible;
        bool title = false;
        for (const std::string &path : location.paths) { if (path.compare(0, 7, "nxsave:") == 0) { title = true; } }
        const std::string &p = location.platform;
        std::string what;
        if (!pc && !location.emulator.empty()) { what = "An emulator's save (" + location.emulator + ")"; }
        else if (title) { what = pc ? "A Switch game, shared with the PC's save" : "A Switch game, kept as this console's own copy"; }
        else if (p == "mac" || p == "windows" || p == "linux") { what = pc ? "A PC game" : "A PC game, kept as its own copy"; }
        else { what = pc ? "A homebrew or port game, shared with the PC's save" : "A game kept as this system's own copy"; }
        return what;
    }

    std::string carryover_group_text(const Model &model, const GameJob &job)
    {
        if (!job.binding) { return {}; }
        (void)model;
        return job.binding->group == "pc" ? "shared with your PC's save" : "kept as " + std::string(job.binding->key.find('.') == std::string::npos ? "its own" : "this system's") + " saves";
    }

    bool carryover_prepare(Model &model, GameJob &job, gss::Cloud *cloud, std::string &error)
    {
        job.binding.reset();
        if (!carryover_enabled(model)) { return true; }
        const gss::Location *location = job.recipe.find_location(job.locationId);
        if (!location) { error = "This game's folder is not set up."; return false; }

        const std::string &gameId = job.recipe.id;
        const std::string choice = carryover_group_choice(model, gameId);
        const gss::carryover::Group wanted = choice == "pc" ? gss::carryover::Group::PcCompatible : choice == "emulation" ? gss::carryover::Group::Emulation : gss::carryover::group_for(*location);
        const double now = model.plat.clock ? model.plat.clock->now() : 0;

        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        const gss::Json stored = file.get("games").get(gameId);
        const bool good = stored.has("key") && stored.get("group").str() == group_name(wanted) && now - stored.get("bound_at").num(0) < REFRESH_SECONDS && stored.get("bound_at").num(0) <= now;
        auto from_stored = [&]()
        {
            auto binding = std::make_shared<gss::CarryoverBinding>();
            binding->key = stored.get("key").str();
            binding->slot = stored.get("slot").str("saves");
            binding->include = strings_of(stored.get("include"));
            binding->exclude = strings_of(stored.get("exclude"));
            binding->group = stored.get("group").str();
            for (const gss::Json &item : stored.get("more").items())
            {
                gss::CarryoverBinding::Extra extra;
                extra.slot = item.get("slot").str(); extra.root = item.get("root").str();
                extra.include = strings_of(item.get("include")); extra.exclude = strings_of(item.get("exclude"));
                if (!extra.slot.empty() && !extra.root.empty()) { binding->more.push_back(std::move(extra)); }
            }
            return binding;
        };
        if (good) { job.binding = from_stored(); return true; }
        if (!cloud)
        {
            // Not yet checked for a while, and nothing to check with: the stored one is still better than nothing for a game that was bound before.
            if (stored.has("key") && stored.get("group").str() == group_name(wanted)) { job.binding = from_stored(); return true; }
            error = "This game has not been registered in the shared library yet; that needs a connection.";
            return false;
        }

        gss::carryover::BindRequest request;
        request.device = gss::carryover::DeviceRef{model.device_id(), model.device(), os_of(model)};
        request.now = gss::carryover::format_time(now);
        request.game.name = job.recipe.name;
        request.game.store_app_id = job.recipe.store_app_id;
        // A game the player picked from the shared library (or that was bound before) is joined by its id, not found again by store id or name.
        request.game.game_id = stored.get("link_game_id").str().empty() ? stored.get("game_id").str() : stored.get("link_game_id").str();
        if (request.game.store_app_id.empty())
        {
            // A recipe without a Steam id (made by hand, or for a console title): the game database knows the title's id, which is how Carryover's shared library matches
            // this game to the same game on a PC. Looked up in pieces, holding nothing: this may run in the Switch's background job.
            const std::string root = model.gamedb_root();
            gss::DbGame known;
            if (!root.empty() && gss::find_in_file(*model.plat.files, root, "games.tsv", "", job.recipe.name, known)) { request.game.store_app_id = known.steam_id; }
        }
        request.game.save_path = job.root;
        request.game.group = wanted;
        // A game with several save locations: this device keeps syncing the one it did, so its folder is not put in another location when the library changes.
        if (stored.has("key") && stored.get("group").str() == group_name(wanted)) { request.game.slot_key = stored.get("slot").str(); }
        request.game.emulator.name = stored.get("link_emulator_name").str().empty() ? gss::carryover::default_emulator_name(*location) : stored.get("link_emulator_name").str();
        if (request.game.emulator.name.empty() && wanted == gss::carryover::Group::Emulation)
        {
            error = "This save is kept as an emulator's save, and its recipe does not say which emulator. Choose the shared-with-PC group, or add an \"emulator\" to the recipe's location.";
            return false;
        }
        if (request.game.emulator.name.empty()) { request.game.emulator.name = "Nintendo Switch (console)"; }   // only names the profile to leave on a move
        // A console's own profile is hidden from other platforms; an emulator (RetroArch, Eden...) runs on several, so it is not restricted.
        request.game.emulator.platforms = (location->platform == "switch" && location->emulator.empty()) ? std::vector<std::string>{"switch"} : std::vector<std::string>{};
        // The recipe's filters become the slot's when this registration creates it (a recipe with no filters leaves "*", which means everything: no filter).
        if (!(location->include.size() == 1 && location->include[0] == "*")) { request.game.slot_include = location->include; }
        request.game.slot_exclude = location->exclude;
        request.move = stored.has("key") && stored.get("group").str() != group_name(wanted);

        gss::carryover::Registration reg;
        if (!gss::carryover::bind_game(*cloud, request, reg, error)) { return false; }
        auto binding = std::make_shared<gss::CarryoverBinding>();
        binding->key = reg.cloud_key;
        binding->slot = reg.slot.key;
        binding->include = reg.slot.include;
        binding->exclude = reg.slot.exclude;
        binding->group = group_name(reg.group);
        // The game's other save locations, each with this device's folder: they are synced along with the main one. One without a folder here waits for one.
        for (const gss::carryover::SlotInfo &other : reg.others)
        {
            const auto found = reg.other_paths.find(other.key);
            if (found == reg.other_paths.end()) { continue; }
            binding->more.push_back(gss::CarryoverBinding::Extra{other.key, found->second, other.include, other.exclude});
        }

        // How this device starts the game goes into the library as well, in Carryover's words, so the shared library says it for every device (best effort: the
        // game is registered and synced either way).
        if (!location->launch.empty())
        {
            gss::carryover::LaunchConfig game, emulator;
            split_location_launch(*location, game, emulator);
            const std::string emulatorId = emulator.empty() ? std::string() : reg.emulator_id;
            if (emulator.empty() || !emulatorId.empty())
            {
                std::string launchError;
                const bool wrote = gss::carryover::update_library(*cloud, [&](gss::carryover::Library &library, std::string &e) { library.set_launch(reg.game_id, request.device, emulatorId, game, emulator, request.now, e); return e.empty(); }, launchError);
                if (!wrote) { model.add_log("could not write how to start " + job.recipe.name + " into the shared library: " + launchError); }
            }
        }

        gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
        gss::Json entry = gss::Json::object();
        entry.set("key", binding->key).set("slot", binding->slot).set("group", binding->group).set("game_id", reg.game_id).set("bound_at", now);
        entry.set("include", strings_json(binding->include)).set("exclude", strings_json(binding->exclude));
        gss::Json more = gss::Json::array();
        for (const gss::CarryoverBinding::Extra &extra : binding->more)
        {
            gss::Json item = gss::Json::object();
            item.set("slot", extra.slot).set("root", extra.root).set("include", strings_json(extra.include)).set("exclude", strings_json(extra.exclude));
            more.push(item);
        }
        entry.set("more", more);
        if (stored.has("link_game_id")) { entry.set("link_game_id", stored.get("link_game_id").str()); }
        if (stored.has("link_emulator_name")) { entry.set("link_emulator_name", stored.get("link_emulator_name").str()); }
        if (!choice.empty()) { entry.set("choice", choice); }
        if (!reg.name.empty()) { entry.set("name", reg.name); }   // the library's name for the game is the one shown
        if (!reg.store_app_id.empty() || stored.has("steam")) { entry.set("steam", reg.store_app_id); }   // and so is its link to Steam
        games.set(gameId, entry);
        file.set("games", games);
        save_file(model, file);
        job.binding = binding;
        return true;
    }

    namespace
    {
        // Opens the cloud and changes library.json there; the write is refused when Drive is not signed in, and nothing is changed unless `edit` changes it.
        // The pictures a change to the library left without a game.
        std::vector<std::string> no_longer(const std::vector<std::string> &before, const std::vector<std::string> &after)
        {
            std::vector<std::string> out;
            for (const std::string &n : before) { if (std::find(after.begin(), after.end(), n) == after.end()) { out.push_back(n); } }
            return out;
        }

        bool edit_library(Model &model, const std::function<bool(gss::carryover::Library &, const std::string &, std::string &)> &edit, std::string &error)
        {
            if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
            if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
            std::string problem;
            auto cloud = model.open_cloud(problem);
            if (!cloud) { error = problem; return false; }
            const std::string now = gss::carryover::format_time(model.plat.clock ? model.plat.clock->now() : 0);
            return gss::carryover::update_library(*cloud, [&](gss::carryover::Library &library, std::string &e) { return edit(library, now, e); }, error);
        }
    } // namespace

    bool carryover_set_cover(Model &model, const std::string &libraryId, const std::string &file, std::string &error)
    {
        return edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.set_cover(libraryId, file, now, e); return e.empty(); }, error);
    }

    std::string carryover_library_id(Model &model, const std::string &gameId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const gss::Json entry = load_file(model).get("games").get(gameId);
        return entry.get("game_id").str().empty() ? entry.get("link_game_id").str() : entry.get("game_id").str();
    }

    namespace
    {
        // The device's own library. NotFound only if there is none: a file that cannot be read now must not be taken for a missing one, or the list would start over from the
        // shared one and lose what was changed here.
        gss::Result read_own_library(gss::FileAccess &files, const std::string &dir, std::string &out)
        {
            if (files.read(dir, OWN_LIBRARY, out)) { return gss::Result::Ok; }
            if (files.exists(dir + "/" + OWN_LIBRARY)) { return gss::Result::Error; }
            // On an SD card a file is replaced by removing it and renaming the new one: in between, or if the power went then, the new one is there under this name. One that is
            // not complete does not parse.
            gss::carryover::Library whole;
            std::string error;
            if (files.read(dir, std::string(OWN_LIBRARY) + ".gss-tmp", out) && !out.empty() && gss::carryover::Library::parse(out, whole, error)) { return gss::Result::Ok; }
            return files.read(dir, OWN_LIBRARY, out) ? gss::Result::Ok : gss::Result::NotFound;   // the other program may just have finished writing it
        }
    } // namespace

    void carryover_attach_library(Model &model, gss::Cloud &cloud)
    {
        if (!carryover_enabled(model)) { return; }
        gss::FileAccess *files = model.plat.files;
        const std::string dir = model.plat.data_dir;
        if (!model.share_library())
        {
            cloud.own_library = std::make_shared<gss::Cloud::OwnLibrary>();
            cloud.own_library->read  = [files, dir](std::string &out) { return read_own_library(*files, dir, out); };
            cloud.own_library->write = [files, dir](const std::string &text) { return files->write(dir, OWN_LIBRARY, text); };
            return;
        }
        static std::mutex merging;
        std::lock_guard<std::mutex> lock(merging);
        std::string text, error;
        const gss::Result there = read_own_library(*files, dir, text);
        if (there == gss::Result::Error) { model.add_log("this device's library could not be read; it is merged into the shared one later"); }
        if (there != gss::Result::Ok) { return; }
        gss::carryover::Library own;
        const bool good = gss::carryover::Library::parse(text, own, error);
        if (good && !gss::carryover::update_library(cloud, [&](gss::carryover::Library &library, std::string &e) { return library.merge(own, e); }, error))
        {
            model.add_log("this device's library could not be shared yet: " + error);   // tried again the next time the cloud is opened
            return;
        }
        if (!good)
        {
            // Never thrown away: it holds what was changed here while the library was not shared.
            if (!files->write(dir, OWN_LIBRARY_DAMAGED, text)) { model.add_log("this device's own library is damaged and could not be set aside: " + error); return; }
        }
        files->remove(dir, OWN_LIBRARY);
        files->remove(dir, std::string(OWN_LIBRARY) + ".gss-tmp");
        model.add_log(good ? "this device's library was merged into the shared one" : "this device's own library is damaged (" + error + "); it is kept as " + OWN_LIBRARY_DAMAGED);
    }

    std::map<std::string, std::string> carryover_steam_ids(Model &model)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::map<std::string, std::string> out;
        const gss::Json file = load_file(model);
        for (const auto &[id, entry] : file.get("games").members()) { if (entry.has("steam")) { out[id] = entry.get("steam").str(); } }
        return out;
    }

    bool carryover_link_steam(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &appId, const std::string &name, std::string &error)
    {
        if (!libraryId.empty() && !edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e)
            {
                library.link_store(libraryId, appId, now, e);
                if (e.empty() && !name.empty()) { library.rename_game(libraryId, name, now, e); }
                return e.empty();
            }, error)) { return false; }
        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
        gss::Json entry = games.get(gameId).is_object() ? games.get(gameId) : gss::Json::object();
        entry.set("steam", appId);
        if (!name.empty()) { entry.set("name", name); }
        games.set(gameId, entry);
        file.set("games", games);
        save_file(model, file);
        return true;
    }

    std::map<std::string, std::string> carryover_names(Model &model)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::map<std::string, std::string> out;
        const gss::Json file = load_file(model);
        for (const auto &[id, entry] : file.get("games").members())
        {
            const std::string name = entry.get("name").str();
            if (!name.empty()) { out[id] = name; }
        }
        return out;
    }

    bool carryover_rename_game(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &name, std::string &error)
    {
        if (name.empty()) { error = "Give the game a name to save it"; return false; }
        if (!libraryId.empty() && !edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.rename_game(libraryId, name, now, e); return e.empty(); }, error)) { return false; }
        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        gss::Json games = file.get("games").is_object() ? file.get("games") : gss::Json::object();
        gss::Json entry = games.get(gameId).is_object() ? games.get(gameId) : gss::Json::object();
        entry.set("name", name);
        games.set(gameId, entry);
        file.set("games", games);
        save_file(model, file);
        return true;
    }

    std::string carryover_bound_slot(Model &model, const std::string &gameId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return load_file(model).get("games").get(gameId).get("slot").str();
    }

    std::string carryover_emulator_id(Model &model, const std::string &gameId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const std::string key = load_file(model).get("games").get(gameId).get("key").str();
        const size_t dot = key.find('.');
        return dot == std::string::npos ? std::string() : key.substr(dot + 1);
    }

    void carryover_refresh_binding(Model &model, const std::string &gameId)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        gss::Json file = load_file(model);
        gss::Json games = file.get("games");
        if (!games.get(gameId).is_object()) { return; }
        gss::Json entry = games.get(gameId);
        entry.set("bound_at", 0);   // read the library again the next time the game is looked at
        games.set(gameId, entry);
        file.set("games", games);
        save_file(model, file);
    }

    // A change that finds nothing to do (already in the trash, already restored) is not an error: another device got there first, which is what the player wanted.
    bool carryover_trash_game(Model &model, const std::string &libraryId, std::string &error)
    {
        return edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.delete_game(libraryId, now, e); return e.empty(); }, error);
    }

    bool carryover_restore_game(Model &model, const std::string &libraryId, std::string &error)
    {
        return edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.restore_game(libraryId, now, e); return e.empty(); }, error);
    }

    // Here and not with the other cover code, because the Switch's background program is built without that.
    void drop_images(Model &model, const std::vector<std::string> &names)
    {
        if (names.empty()) { return; }
        for (const std::string &n : names) { model.plat.files->remove(model.plat.data_dir, "covers/" + n); }
        if (!model.share_covers()) { return; }
        std::string problem;
        auto cloud = model.open_cloud(problem);
        for (const std::string &n : names)
        {
            if (!cloud || !cloud->remove(std::string(gss::carryover::COVERS_DIR) + "/" + n)) { model.add_log("delete cloud images: " + (cloud ? cloud->last_error() : problem)); return; }
        }
    }

    bool carryover_delete_game_forever(Model &model, const std::string &libraryId, bool withSaves, std::string &error)
    {
        if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
        if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
        if (withSaves)
        {
            std::string problem;
            auto cloud = model.open_cloud(problem);
            if (!cloud) { error = problem; return false; }
            gss::carryover::Library library;
            std::vector<std::string> keys;
            if (!gss::carryover::read_library(*cloud, library, error)) { return false; }
            if (library.read_only()) { error = "The shared library is from a newer Carryover than this app understands, so it is left as it is."; return false; }
            if (!gss::carryover::save_keys_of(*cloud, library, libraryId, keys, error)) { return false; }
            if (!gss::carryover::purge_saves(*cloud, keys, error)) { return false; }
        }
        std::vector<std::string> gone;
        if (!edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e)
            { const std::vector<std::string> before = library.images(true); library.delete_game_forever(libraryId, now, e); gone = no_longer(before, library.images(true)); return e.empty(); }, error)) { return false; }
        drop_images(model, gone);
        return true;
    }

    bool carryover_read_leftovers(Model &model, std::vector<gss::carryover::Leftover> &out, std::string &error)
    {
        if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
        if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
        std::string problem;
        auto cloud = model.open_cloud(problem);
        if (!cloud) { error = problem; return false; }
        gss::carryover::Library library;
        return gss::carryover::read_library(*cloud, library, error) && gss::carryover::list_leftovers(*cloud, library, out, error);
    }

    bool carryover_restore_leftover(Model &model, const std::string &key, std::string &gameId, std::string &error)
    {
        if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
        if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
        std::string problem;
        auto cloud = model.open_cloud(problem);
        if (!cloud) { error = problem; return false; }
        const gss::carryover::DeviceRef device{model.device_id(), model.device(), os_of(model)};
        const std::string now = gss::carryover::format_time(model.plat.clock ? model.plat.clock->now() : 0);
        return gss::carryover::update_library(*cloud, [&](gss::carryover::Library &library, std::string &e) { return gss::carryover::restore_leftover_saves(*cloud, library, device, key, now, gameId, e); }, error);
    }

    bool carryover_delete_leftover(Model &model, const std::string &key, std::string &error)
    {
        if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
        if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
        std::string problem;
        auto cloud = model.open_cloud(problem);
        if (!cloud) { error = problem; return false; }
        gss::carryover::Library library;
        if (!gss::carryover::read_library(*cloud, library, error)) { return false; }
        if (!gss::carryover::valid_save_key(key) || !library.is_leftover(key)) { error = "A game in the library uses these saves."; return false; }
        return gss::carryover::purge_saves(*cloud, {key}, error);
    }

    bool carryover_read_save_locations(Model &model, const std::string &gameId, const std::string &libraryId, std::vector<SaveLocation> &out, std::string &error)
    {
        out.clear();
        if (!model.plat.cloud) { error = "There is no cloud to talk to."; return false; }
        if (!model.plat.cloud->signed_in()) { error = "Sign in to " + model.plat.cloud->name() + " first."; return false; }
        auto cloud = model.open_cloud(error);
        if (!cloud) { return false; }
        gss::carryover::Library library;
        if (!gss::carryover::read_library(*cloud, library, error)) { return false; }
        gss::carryover::GameInfo game;
        if (!library.game(libraryId, game) || game.deleted) { error = "That game is no longer in the shared library."; return false; }
        const std::string emulatorId = carryover_emulator_id(model, gameId), main = carryover_bound_slot(model, gameId);
        const std::map<std::string, std::string> mine = library.device_paths(libraryId, model.device_id(), emulatorId);
        for (const gss::carryover::SlotInfo &slot : library.slots_of(libraryId, emulatorId))
        {
            SaveLocation row{slot.key, slot.label.empty() ? slot.key : slot.label, slot.include, slot.exclude, "", slot.key == main || (main.empty() && out.empty()),
                             library.slot_folders(libraryId, emulatorId, slot.key, model.device_id())};
            const auto found = mine.find(slot.key);
            if (found != mine.end()) { row.here = found->second; }
            out.push_back(std::move(row));
        }
        return true;
    }

    bool carryover_edit_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, const std::string &label,
                                      const std::vector<std::string> &include, const std::vector<std::string> &exclude, std::string &error)
    {
        const std::string emulatorId = carryover_emulator_id(model, gameId);
        const bool ok = edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.edit_slot(libraryId, emulatorId, key, label, include, exclude, now, e); return e.empty(); }, error);
        if (ok) { carryover_refresh_binding(model, gameId); }
        return ok;
    }

    bool carryover_remove_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, std::string &error)
    {
        const std::string emulatorId = carryover_emulator_id(model, gameId);
        const gss::carryover::DeviceRef device{model.device_id(), model.device(), os_of(model)};
        const bool ok = edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.remove_slot(libraryId, emulatorId, key, device, now, e); return e.empty(); }, error);
        if (ok) { carryover_refresh_binding(model, gameId); }
        return ok;
    }

    bool carryover_add_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &label, const std::string &path, std::string &error,
                                     const std::vector<std::string> &include)
    {
        const std::string emulatorId = carryover_emulator_id(model, gameId);
        const gss::carryover::DeviceRef device{model.device_id(), model.device(), os_of(model)};
        std::string key;
        const bool ok = edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) 
        {
            if (library.add_slot(libraryId, emulatorId, label, device, path, now, key, e) && !include.empty()) { library.edit_slot(libraryId, emulatorId, key, label, include, {}, now, e); }
            return e.empty();
        }, error);
        if (ok) { carryover_refresh_binding(model, gameId); }
        return ok;
    }

    bool carryover_set_save_location_folder(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, const std::string &path, std::string &error)
    {
        const std::string emulatorId = carryover_emulator_id(model, gameId);
        const gss::carryover::DeviceRef device{model.device_id(), model.device(), os_of(model)};
        const bool ok = edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e) { library.set_slot_path(libraryId, device, emulatorId, key, path, now, e); return e.empty(); }, error);
        if (ok) { carryover_refresh_binding(model, gameId); }
        return ok;
    }

    bool carryover_can_take_over(const Model &model, const std::string &platform) { return platform.empty() || platform == os_of(model); }

    bool carryover_forget_device(Model &model, const std::string &deviceId, std::string &error)
    {
        if (deviceId.empty() || deviceId == model.device_id()) { error = "That is this device."; return false; }
        return edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e)
                            {
                                if (!library.has_device(deviceId)) { e = "The library has no settings of that device."; return false; }
                                return library.forget_device(deviceId, now, e);
                            }, error);
    }

    bool carryover_take_over_device(Model &model, const std::string &deviceId, std::string &error)
    {
        if (deviceId.empty() || deviceId == model.device_id()) { error = "That is this device."; return false; }
        if (!play_marker_games(model).empty()) { error = "A game is being played, or its save is still being uploaded. Try again when it is done."; return false; }
        return edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e)
                            {
                                if (!library.has_device(deviceId)) { e = "The library has no settings of that device."; return false; }
                                if (!carryover_can_take_over(model, library.device_platform(deviceId))) { e = "That device runs on another system, so its save folders are not where this device keeps them."; return false; }
                                return library.move_device(deviceId, model.device_id(), now, e);
                            }, error);
    }

    bool carryover_read_trash(Model &model, std::vector<gss::carryover::TrashedGame> &out, std::string &error)
    {
        std::vector<std::string> gone;
        if (!edit_library(model, [&](gss::carryover::Library &library, const std::string &now, std::string &e)
                          {
                              const std::vector<std::string> before = library.images(true);
                              library.expire_trash(now, e);
                              if (!e.empty()) { return false; }
                              gone = no_longer(before, library.images(true));
                              out  = library.trash();
                              return true;
                          }, error)) { return false; }
        drop_images(model, gone);
        return true;
    }

    bool carryover_write_launch(Model &model, const std::string &gameId, std::string &error)
    {
        if (!carryover_enabled(model) || !model.plat.cloud) { return true; }
        const GameEntry *game = model.find(gameId);
        if (!game || !game->location) { return true; }
        std::string libraryId;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            libraryId = load_file(model).get("games").get(gameId).get("game_id").str();
        }
        if (libraryId.empty()) { return true; }
        gss::carryover::LaunchConfig mine, emulator;
        split_location_launch(*game->location, mine, emulator);
        if (!emulator.empty()) { return true; }   // an emulator's game keeps its command on the emulator's entry; not edited here
        std::string problem;
        auto cloud = model.open_cloud(problem);
        if (!cloud) { error = problem; return false; }
        const gss::carryover::DeviceRef device{model.device_id(), model.device(), os_of(model)};
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        return gss::carryover::update_library(*cloud, [&](gss::carryover::Library &library, std::string &e)
                                              { return library.set_launch(libraryId, device, "", mine, emulator, gss::carryover::format_time(now), e); }, error);
    }
} // namespace gssui
