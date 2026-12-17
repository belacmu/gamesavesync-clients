#include "titles_ui.hpp"

#include "gamedb_ui.hpp"
#include "model.hpp"

#include "gss/gamedb.hpp"
#include "gss/json.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace gssui
{
    namespace
    {
        std::string lower(std::string text)
        {
            for (char &c : text) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
            return text;
        }

        // "nxsave:<id>[:user]" -> the lower-case id, else "".
        std::string title_of_path(const std::string &path)
        {
            if (path.compare(0, 7, "nxsave:") != 0) { return {}; }
            const size_t colon = path.find(':', 7);
            return lower(path.substr(7, colon == std::string::npos ? std::string::npos : colon - 7));
        }
    } // namespace

    bool title_recipe(const Model &model, const std::string &titleId, std::string &recipeId, bool &added)
    {
        const std::string wanted = lower(titleId);
        for (const GameEntry &g : model.games)
        {
            for (const gss::Location *location : g.recipe.for_platform(model.plat.id))
            {
                for (const std::string &path : location->paths)
                {
                    if (title_of_path(path) == wanted) { recipeId = g.recipe.id; added = g.added; return true; }
                }
                // a homebrew program started through its shortcut: that title's id is how the recipe starts it
                if (lower(location->launch.exe) == "switch:" + wanted) { recipeId = g.recipe.id; added = g.added; return true; }
            }
        }
        return false;
    }

    std::string title_hint(const Model &model, const std::string &titleId)
    {
        std::string recipeId;
        bool added = false;
        if (!title_recipe(model, titleId, recipeId, added)) { return {}; }
        const GameEntry *g = model.find(recipeId);
        if (!g || !g->location) { return {}; }
        bool viaSave = false;
        for (const std::string &path : g->location->paths) { if (title_of_path(path) == lower(titleId)) { viaSave = true; } }
        if (!viaSave) { return "homebrew"; }
        return g->location->group == "pc" ? "shared with the PC's save" : std::string();
    }

    std::vector<TitleInfo> titles_to_add(const Model &model, const std::vector<TitleInfo> &all)
    {
        std::vector<TitleInfo> out;
        for (const TitleInfo &title : all)
        {
            std::string id;
            bool added = false;
            if (title_recipe(model, title.id, id, added) && added) { continue; }
            out.push_back(title);
        }
        std::sort(out.begin(), out.end(), [](const TitleInfo &a, const TitleInfo &b)
        {
            const std::string x = gss::normalize_title(a.name), y = gss::normalize_title(b.name);
            return x != y ? x < y : a.id < b.id;
        });
        return out;
    }

    std::string recipe_for_name(Model &model, const std::string &name, std::string &error)
    {
        std::string id = gss::slug(name);
        if (id == "device") { id = "game"; }
        std::string unique = id;
        for (int n = 2; model.find(unique); ++n) { unique = id + "-" + std::to_string(n); }
        gss::Json include = gss::Json::array(), paths = gss::Json::array();
        include.push("*");
        gss::Json loc = gss::Json::object(), locations = gss::Json::array(), recipe = gss::Json::object();
        loc.set("id", "custom-" + model.plat.id).set("platform", model.plat.id).set("app", "Added by hand on " + model.device()).set("paths", paths).set("include", include);
        locations.push(loc);
        recipe.set("schema", 1).set("id", unique).set("name", name).set("locations", locations).set("notes", "Made on this device. Every file in its save folder is synced.");
        if (!model.plat.files->write(model.plat.data_dir, "recipes/" + unique + ".json", recipe.dump(true))) { error = "could not save the game's recipe"; return {}; }
        model.reload_recipes();
        if (!model.find(unique) || !model.find(unique)->supported) { error = "the game was saved but could not be read back"; return {}; }
        return unique;
    }

    bool set_recipe_launch(Model &model, const std::string &recipeId, const std::string &exe, std::string &error)
    {
        gss::carryover::LaunchConfig launch;
        launch.exe = exe;
        return set_recipe_launch(model, recipeId, launch, {}, error);
    }

    bool set_recipe_launch(Model &model, const std::string &recipeId, const gss::carryover::LaunchConfig &launch, std::string &error)
    {
        return set_recipe_launch(model, recipeId, launch, {}, error);
    }

    bool set_recipe_launch(Model &model, const std::string &recipeId, const gss::carryover::LaunchConfig &launch, const std::vector<std::string> &processes, std::string &error)
    {
        const GameEntry *entry = model.find(recipeId);
        if (!entry || !entry->location) { error = "The game is not in the list."; return false; }
        if (!model.set_device_launch(recipeId, launch, entry->location->id, processes)) { error = "could not save how the game starts"; return false; }
        return true;
    }

    void script_launch(const Model &model, const std::string &script, gss::carryover::LaunchConfig &launch, std::vector<std::string> &processes)
    {
        auto quote = [](const std::string &text)
        {
            std::string out = "\"";
            for (const char c : text) { if (c == '"' || c == '\\') { out += '\\'; } out += c; }
            return out + "\"";
        };
        launch = gss::carryover::LaunchConfig{};
        if (!model.plat.port_launcher.empty()) { launch.exe = model.plat.port_launcher; launch.args = quote(script); }
        else { launch.exe = script; }
        const size_t slash = script.find_last_of('/');
        std::string tail = script;
        if (slash != std::string::npos)
        {
            const size_t before = slash == 0 ? std::string::npos : script.find_last_of('/', slash - 1);
            tail = before == std::string::npos ? script.substr(slash + 1) : script.substr(before + 1);
        }
        processes = {"cmdline:" + tail};
    }

    bool title_is_shortcut(const Model &model, const TitleInfo &title)
    {
        std::string recipeId;
        bool added = false;
        if (title_recipe(model, title.id, recipeId, added))
        {
            const GameEntry *g = model.find(recipeId);
            if (g && g->location)
            {
                for (const std::string &path : g->location->paths) { if (title_of_path(path) == lower(title.id)) { return false; } }   // a recipe keeps its save in the title's own data
                return true;                                                                                                        // a recipe starts it for a program's folder
            }
        }
        // Retail games have an id like 0100XXXXXXXXY000; the shortcuts that homebrew tools install (forwarders) get ids that do not look like that.
        const std::string id = lower(title.id);
        return !(id.size() == 16 && id.compare(0, 2, "01") == 0 && id.compare(13, 3, "000") == 0);
    }

    std::string name_from_file(const std::string &path)
    {
        std::string name = path;
        const size_t slash = name.find_last_of('/');
        if (slash != std::string::npos) { name = name.substr(slash + 1); }
        const size_t dot = name.find_last_of('.');
        if (dot != std::string::npos && dot > 0) { name = name.substr(0, dot); }
        // "Game Name (USA) [!]" -> "Game Name": the tags in brackets are the dump's, not the game's
        for (const char open : {'(', '['})
        {
            const size_t at = name.find(open);
            if (at != std::string::npos && at > 0) { name = name.substr(0, at); }
        }
        for (char &c : name) { if (c == '_') { c = ' '; } }
        // A file named in lower case ("insaniquarium") reads better with capitals; one that has any is left as written.
        if (std::none_of(name.begin(), name.end(), [](unsigned char c) { return std::isupper(c) != 0; }))
        {
            bool start = true;
            for (char &c : name) { if (start && std::isalpha(static_cast<unsigned char>(c))) { c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); } start = (c == ' '); }
        }
        while (!name.empty() && (name.back() == ' ' || name.back() == '-' || name.back() == '.')) { name.pop_back(); }
        while (!name.empty() && name.front() == ' ') { name.erase(name.begin()); }
        return name;
    }

    std::string recipe_for_rom(Model &model, const std::string &name, const std::string &romFile, const std::string &emulator, const std::vector<std::string> &folders, std::string &error)
    {
        std::string id = gss::slug(name);
        if (id == "device") { id = "game"; }
        std::string unique = id;
        for (int n = 2; model.find(unique); ++n) { unique = id + "-" + std::to_string(n); }
        // An emulator keeps every game's saves in one folder, named after the game's file: only this game's are this recipe's.
        std::string base = romFile;
        const size_t slash = base.find_last_of('/');
        if (slash != std::string::npos) { base = base.substr(slash + 1); }
        const size_t dot = base.find_last_of('.');
        if (dot != std::string::npos && dot > 0) { base = base.substr(0, dot); }
        gss::Json include = gss::Json::array(), paths = gss::Json::array();
        for (const std::string &folder : folders) { paths.push(folder); }
        include.push(base + ".*");
        gss::Json loc = gss::Json::object(), locations = gss::Json::array(), recipe = gss::Json::object();
        loc.set("id", "rom-" + model.plat.id).set("platform", model.plat.id).set("app", emulator + " on this device").set("paths", paths).set("include", include)
           .set("group", "emulation").set("emulator", emulator).set("status", "untested").set("status_note", "Made on this device from a game file; only this game's files in the emulator's save folder are synced.");
        locations.push(loc);
        recipe.set("schema", 1).set("id", unique).set("name", name).set("locations", locations).set("notes", "Made on this device from a game file played in " + emulator + ".");
        if (!model.plat.files->write(model.plat.data_dir, "recipes/" + unique + ".json", recipe.dump(true))) { error = "could not save the game's recipe"; return {}; }
        model.reload_recipes();
        if (!model.find(unique) || !model.find(unique)->supported) { error = "the game was saved but could not be read back"; return {}; }
        return unique;
    }

    std::string recipe_from_title(Model &model, const TitleInfo &title, std::string &error)
    {
        std::string existing;
        bool added = false;
        if (title_recipe(model, title.id, existing, added))
        {
            if (added) { error = "This game is already added."; return {}; }
            const GameEntry *g = model.find(existing);
            if (g && g->location && g->supported) { return existing; }
        }
        std::string id = gss::slug(title.name);
        if (id == "device") { id = "title-" + lower(title.id); }
        if (model.find(id)) { id += "-" + lower(title.id.size() > 4 ? title.id.substr(title.id.size() - 4) : title.id); }   // a recipe of that name that is not for this title
        if (model.find(id)) { error = "A game with that name is already in the list."; return {}; }

        gss::Json include = gss::Json::array(), paths = gss::Json::array();
        include.push("*");
        paths.push("nxsave:" + title.id);
        gss::Json loc = gss::Json::object(), locations = gss::Json::array(), recipe = gss::Json::object();
        loc.set("id", "switch-title").set("platform", model.plat.id).set("app", "Installed on this console")
           .set("paths", paths).set("include", include).set("status", "untested").set("status_note", "Made from the games installed on this console; the whole save data is synced.");
        locations.push(loc);
        recipe.set("schema", 1).set("id", id).set("name", title.name).set("locations", locations)
              .set("notes", "Made on this device from an installed game. Its save data is kept as this console's own copy; every file in it is synced.");
        // The game database may know it (a Steam id): how a copy of the same game on a PC is found in the shared library.
        gss::DbGame known;
        const std::string root = model.gamedb_root();
        if (!root.empty() && gss::find_in_file(*model.plat.files, root, "games.tsv", "", title.name, known) && !known.steam_id.empty())
        {
            gss::Json links = gss::Json::object();
            links.set("steam", std::strtoll(known.steam_id.c_str(), nullptr, 10));
            recipe.set("links", links);
        }
        if (!model.plat.files->write(model.plat.data_dir, "recipes/" + id + ".json", recipe.dump(true))) { error = "could not save the game's recipe"; return {}; }
        model.reload_recipes();
        if (!model.find(id) || !model.find(id)->supported) { error = "the game was saved but could not be read back"; return {}; }
        return id;
    }
} // namespace gssui
