#include "gamedb_ui.hpp"

#include "model.hpp"

#include "gss/json.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <mutex>

namespace gssui
{
    const gss::GameDb *gamedb_for(Model &model)
    {
        static std::mutex mutex;
        static std::unique_ptr<gss::GameDb> db;
        static std::string loadedFrom;
        std::lock_guard<std::mutex> lock(mutex);
        const std::string root = model.gamedb_root();
        if (root.empty()) { return nullptr; }
        if (!db || loadedFrom != root)
        {
            auto fresh = std::make_unique<gss::GameDb>();
            std::string error;
            if (!fresh->load(*model.plat.files, root, "games.tsv", error)) { return nullptr; }
            db = std::move(fresh);
            loadedFrom = root;
        }
        return db.get();
    }

    SuggestResult suggest_saves(Model &model, const std::string &steamId, const std::string &name)
    {
        SuggestResult result;
        const std::string root = model.gamedb_root();
        gss::DbGame game;
        if (root.empty() || !gss::find_in_file(*model.plat.files, root, "games.tsv", steamId, name, game)) { return result; }
        result.matched = game.name;
        gss::DbEnv env;
        env.home = model.plat.home_dir;
        env.search_roots = model.plat.save_search_roots;
        for (const gss::SaveSpot &spot : gss::save_spots(*model.plat.files, game, env, 12))
        {
            SaveSuggestion s;
            s.folder = spot.folder; s.include = spot.include; s.exists = spot.exists;
            std::vector<gss::FileEntry> files;
            if (s.exists && model.plat.files->list(spot.folder, files))
            {
                for (const gss::FileEntry &file : files)
                {
                    if (!s.include.empty() && !gss::matches_any(s.include, file.path)) { continue; }
                    ++s.files; s.bytes += file.size; s.newest = std::max(s.newest, file.mtime);
                }
            }
            result.suggestions.push_back(std::move(s));
        }
        std::stable_sort(result.suggestions.begin(), result.suggestions.end(), [](const SaveSuggestion &a, const SaveSuggestion &b)
        {
            if ((a.files > 0) != (b.files > 0)) { return a.files > 0; }
            return a.exists && !b.exists;
        });
        return result;
    }

    std::string suggestion_state(const SaveSuggestion &s, double now)
    {
        if (s.files > 0) { return "found - " + std::to_string(s.files) + (s.files == 1 ? " file - " : " files - ") + size_text(s.bytes) + (s.newest > 0 ? " - " + ago_text(now, static_cast<double>(s.newest)) : std::string()); }
        return s.exists ? "Folder exists, no saves" : "Not on this device";
    }

    std::string recipe_from_db(Model &model, const gss::DbGame &game, std::string &error)
    {
        std::string id = gss::slug(game.name);
        if (id == "device") { id = "game"; }
        if (const GameEntry *existing = model.find(id))
        {
            if (existing->location && existing->supported) { return id; }   // a recipe already covers this game here
            id += "-" + model.plat.id;                                       // one that does not: ours sits beside it
        }
        if (model.find(id)) { return id; }

        gss::DbEnv env;
        env.home = model.plat.home_dir;
        env.search_roots = model.plat.save_search_roots;
        const std::vector<gss::SaveSpot> spots = gss::save_spots(*model.plat.files, game, env, 6);

        gss::Json paths = gss::Json::array(), include = gss::Json::array();
        std::vector<std::string> patterns;
        bool whole = false;   // one of the places is a folder of which everything counts
        for (const gss::SaveSpot &spot : spots)
        {
            paths.push(spot.folder);
            whole = whole || spot.include.empty();
            for (const std::string &p : spot.include) { if (std::find(patterns.begin(), patterns.end(), p) == patterns.end()) { patterns.push_back(p); } }
        }
        // One list of patterns for the whole location: the ones the templates end in, or everything.
        if (!whole && patterns.size() == 1) { include.push(patterns[0]); } else { include.push("*"); }

        gss::Json loc = gss::Json::object(), locations = gss::Json::array(), recipe = gss::Json::object();
        loc.set("id", "db-" + model.plat.id).set("platform", model.plat.id).set("group", "pc").set("app", "From the game database")
           .set("paths", paths).set("include", include).set("status", "guess").set("status_note", "Found from the game database; check that it is the right folder.");
        locations.push(loc);
        recipe.set("schema", 1).set("id", id).set("name", game.name).set("locations", locations)
              .set("notes", "Made on this device from the game database (Ludusavi's manifest). Every file in the folder that matches is synced.");
        if (!game.steam_id.empty()) { gss::Json links = gss::Json::object(); links.set("steam", std::strtoll(game.steam_id.c_str(), nullptr, 10)); recipe.set("links", links); }
        if (!model.plat.files->write(model.plat.data_dir, "recipes/" + id + ".json", recipe.dump(true))) { error = "could not save the game's recipe"; return {}; }
        model.reload_recipes();
        if (!model.find(id)) { error = "the game was saved but could not be read back"; return {}; }
        return id;
    }
} // namespace gssui
