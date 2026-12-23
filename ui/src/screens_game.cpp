// A game's page, as Carryover's: the cover, the name, how it is doing, and Play / Sync now / Edit / More; under them the Saves card (this device against Drive) and the Backups
// card. It opens with the cursor on Back, so the A that opened it can never start the game by accident: Play is one press down.
#include "art.hpp"
#include "carryover_ui.hpp"
#include "covers.hpp"
#include "steam_search.hpp"
#include "chrome.hpp"
#include "covers.hpp"
#include "gamedb_ui.hpp"
#include "nav.hpp"
#include "play.hpp"
#include "titles_ui.hpp"

#include "gss/carryover_library.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

namespace gssui
{
    namespace
    {
        // Saves how this device starts the game, here and (best effort) in the shared library, where Carryover keeps it.
        void save_launch(Ctx &c, const std::string &id, const gss::carryover::LaunchConfig &launch, const std::vector<std::string> &processes)
        {
            std::string error;
            if (!set_recipe_launch(c.model, id, launch, processes, error)) { c.nav.push(make_message("Not saved", error, Tone::Warn)); return; }
            c.model.revision++;
            if (!carryover_enabled(c.model)) { return; }
            Model *model = &c.model;
            const std::string name = id;
            if (!c.worker.start([model, name]()
                {
                    std::string e;
                    if (!carryover_write_launch(*model, name, e) && !e.empty()) { model->add_log("could not write how to start " + name + " into the shared library: " + e); }
                }))
            {
                c.model.add_log("how to start " + id + " is saved on this device; the shared library was busy and has not been told");
            }
        }

        // Asks the console for the games installed on it and the shortcuts on its HOME menu, then lists them (games first). Used by the Edit page: a console game starts by
        // its title id, which is how "Executable" reads on a Switch for anything that is not a homebrew file.
        class TitleWait : public Screen
        {
            public:
                explicit TitleWait(std::function<void(Ctx &, const TitleInfo &)> chosen) : m_chosen(std::move(chosen)), m_shared(std::make_shared<Shared>()) {}
                std::string title(const Model &) const override { return "From the Switch menu"; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Back, "Cancel")}; }
                void draw(Frame &f, Rect content, Ctx &) override
                {
                    const int pad = f.m.u(32);
                    f.canvas.text(content.x + pad, content.y + pad, "Asking the console for its games...", f.m.body(), f.theme.text_dim);
                    m_animated = true;
                }
                bool animated() const override { return true; }
                void update(Ctx &ctx, float) override
                {
                    if (!m_started)
                    {
                        if (ctx.worker.busy()) { return; }
                        m_started = true;
                        Model *model = &ctx.model;
                        auto shared  = m_shared;
                        ctx.worker.start([model, shared]()
                        {
                            std::vector<TitleInfo> titles;
                            std::string error;
                            const bool ok = model->plat.list_titles && model->plat.list_titles(titles, error);
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->ok = ok; shared->error = error; shared->titles = std::move(titles); shared->finished = true;
                        });
                        return;
                    }
                    std::vector<TitleInfo> titles;
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (!m_shared->finished) { return; }
                        if (!m_shared->ok) { m_error = m_shared->error.empty() ? std::string("Try again in a moment.") : m_shared->error; }
                        titles = std::move(m_shared->titles);
                    }
                    if (!m_error.empty()) { ctx.nav.replace(make_message("The console would not list its games", m_error, Tone::Warn)); return; }
                    if (titles.empty()) { ctx.nav.replace(make_message("Nothing to choose", "The console did not list any games.", Tone::Neutral)); return; }
                    const Model *model = &ctx.model;
                    std::stable_partition(titles.begin(), titles.end(), [model](const TitleInfo &t) { return !title_is_shortcut(*model, t); });
                    std::vector<std::string> names;
                    for (const TitleInfo &t : titles) { names.push_back(t.name + (title_is_shortcut(ctx.model, t) ? "  -  shortcut" : std::string())); }
                    auto chosen = m_chosen;
                    ctx.nav.replace(make_choice_list("From the Switch menu", "A game installed on the console, or the shortcut of a homebrew program (listed after the games).", names, -1,
                        [titles, chosen](Ctx &c, int index) { if (index >= 0 && index < static_cast<int>(titles.size())) { chosen(c, titles[static_cast<size_t>(index)]); } }));
                }
                void key(Ctx &ctx, Key k) override { if (k == Key::Back) { ctx.nav.pop(); } }

            private:
                struct Shared
                {
                    std::mutex mutex;
                    bool finished{false}, ok{false};
                    std::string error;
                    std::vector<TitleInfo> titles;
                };
                std::function<void(Ctx &, const TitleInfo &)> m_chosen;
                std::shared_ptr<Shared> m_shared;
                bool m_started{false}, m_animated{false};
                std::string m_error;
        };

        std::string join_list(const std::vector<std::string> &items)
        {
            std::string out;
            for (const std::string &item : items) { out += (out.empty() ? "" : ", ") + item; }
            return out;
        }

        // Filters are typed on one line, separated by commas (Carryover's editor takes one per line or separated by commas).
        std::vector<std::string> split_list(const std::string &text)
        {
            std::vector<std::string> out;
            std::string part;
            auto flush = [&]()
            {
                const size_t a = part.find_first_not_of(" \t"), b = part.find_last_not_of(" \t");
                if (a != std::string::npos) { out.push_back(part.substr(a, b - a + 1)); }
                part.clear();
            };
            for (const char ch : text) { if (ch == ',' || ch == '\n') { flush(); } else { part += ch; } }
            flush();
            return out;
        }

        void open_save_locations(Ctx &ctx, const std::string &id, const std::string &name);

        // The Saves card of Carryover's editor: every save location of the game with its name and filters (shared by every device), this device's folder for it and the
        // other devices' folders. A location can be renamed, filtered, given a folder here, removed (the game keeps one) and added.
        std::unique_ptr<Screen> make_save_locations(const std::string &id, const std::string &name, std::string libraryId, std::vector<SaveLocation> locations)
        {
            return make_rows_screen("Save locations of " + name, [id, name, libraryId, locations](Ctx &)
            {
                std::vector<RowSpec> rows;
                auto changed = [id, name](Ctx &c, bool ok, const std::string &problem)
                {
                    c.nav.pop();   // this screen shows the old list
                    if (!ok) { c.nav.push(make_message("That did not work", problem, Tone::Bad)); return; }
                    open_save_locations(c, id, name);
                };
                for (const SaveLocation &location : locations)
                {
                    rows.push_back({location.label, location.here.empty() ? std::string("no folder here: not synced on this device") : location.main ? "synced from " + short_path(location.here, 30) : "synced from " + short_path(location.here, 30), false, nullptr});
                    rows.push_back({"Name", location.label, true, [id, libraryId, location, changed](Ctx &c)
                        {
                            c.nav.push(make_text_input("Name of this save location", location.label, 40, [id, libraryId, location, changed](Ctx &c2, const std::string &text)
                            {
                                if (text.empty() || text == location.label) { return; }
                                c2.nav.push(make_working("Save location", "Saving...",
                                    [id, libraryId, location, text](Model &m, std::string &e) { return carryover_edit_save_location(m, id, libraryId, location.key, text, location.include, location.exclude, e); },
                                    changed));
                            }));
                        }});
                    // This device's folder. The main location's is the game's save folder (the Edit page's row above chooses it); another one is chosen here.
                    rows.push_back({"Folder on this device", location.here.empty() ? std::string("not chosen") : short_path(location.here, 40), !location.main,
                        [id, libraryId, location, name, changed](Ctx &c)
                        {
                            std::string start = c.model.plat.browse_root;
                            if (!location.here.empty() && c.model.plat.files && c.model.plat.files->exists(location.here)) { start = location.here; }
                            c.nav.push(make_folder_picker("Choose the folder for " + location.label, start, [id, libraryId, location, changed](Ctx &c2, const std::string &folder)
                            {
                                c2.nav.push(make_working("Save location", "Saving...",
                                    [id, libraryId, location, folder](Model &m, std::string &e) { return carryover_set_save_location_folder(m, id, libraryId, location.key, folder, e); }, changed));
                            }, location.elsewhere));
                        }});
                    for (const gss::carryover::Elsewhere &other : location.elsewhere) { rows.push_back({"On " + other.device, short_path(other.path, 40), false, nullptr}); }
                    const bool include = true;
                    for (const bool which : {include, !include})
                    {
                        const std::vector<std::string> &now = which ? location.include : location.exclude;
                        rows.push_back({which ? "Only these files" : "Leave out", now.empty() ? std::string(which ? "everything" : "nothing") : join_list(now), true, [id, libraryId, location, which, changed](Ctx &c)
                            {
                                c.nav.push(make_text_input(which ? "Only sync files matching (separate with commas)" : "Never sync files matching (separate with commas)", join_list(which ? location.include : location.exclude), 200,
                                    [id, libraryId, location, which, changed](Ctx &c2, const std::string &text)
                                    {
                                        std::vector<std::string> inc = location.include, exc = location.exclude;
                                        (which ? inc : exc) = split_list(text);
                                        if (inc == location.include && exc == location.exclude) { return; }
                                        c2.nav.push(make_working("Save location", "Saving...",
                                            [id, libraryId, location, inc, exc](Model &m, std::string &e) { return carryover_edit_save_location(m, id, libraryId, location.key, location.label, inc, exc, e); },
                                            changed));
                                    }));
                            }});
                    }
                    if (!location.main && !location.here.empty())
                    {
                        rows.push_back({"Stop syncing it on this device", "", true, [id, libraryId, location, changed](Ctx &c)
                            {
                                c.nav.push(make_working("Save location", "Saving...",
                                    [id, libraryId, location](Model &m, std::string &e) { return carryover_set_save_location_folder(m, id, libraryId, location.key, "", e); }, changed));
                            }});
                    }
                    // The main location is where this device keeps the game's save folder; taking it out would leave that folder without a place in the cloud.
                    if (locations.size() > 1 && !location.main)
                    {
                        rows.push_back({"Remove this save location", "", true, [id, libraryId, location, name, changed](Ctx &c)
                            {
                                c.nav.push(make_dialog("Remove save location", "Remove \"" + location.label + "\" from " + name + " on every device? Its cloud saves and backups are kept.",
                                    {{"Cancel", Tone::Neutral}, {"Remove", Tone::Bad}},
                                    [id, libraryId, location, changed](Ctx &c2, int choice)
                                    {
                                        if (choice != 1) { return; }
                                        c2.nav.push(make_working("Save location", "Removing...",
                                            [id, libraryId, location](Model &m, std::string &e) { return carryover_remove_save_location(m, id, libraryId, location.key, e); }, changed));
                                    }, Tone::Warn, 0));
                            }});
                    }
                }
                rows.push_back({"Add a save location", "", true, [id, libraryId, name, changed](Ctx &c)
                    {
                        c.nav.push(make_text_input("Name of the new save location", "", 40, [id, libraryId, name, changed](Ctx &c2, const std::string &label)
                        {
                            if (label.empty()) { return; }
                            c2.nav.push(make_folder_picker("Choose the folder for " + label, c2.model.plat.browse_root, [id, libraryId, label, changed](Ctx &c3, const std::string &folder)
                            {
                                c3.nav.push(make_working("Save location", "Adding...",
                                    [id, libraryId, label, folder](Model &m, std::string &e) { return carryover_add_save_location(m, id, libraryId, label, folder, e); }, changed));
                            }));
                        }));
                    }});
                return rows;
            });
        }

        void open_save_locations(Ctx &ctx, const std::string &id, const std::string &name)
        {
            const std::string libraryId = carryover_library_id(ctx.model, id);
            if (libraryId.empty()) { ctx.nav.push(make_message("Not in the shared library yet", "This game joins the shared library with its first sync.", Tone::Neutral)); return; }
            auto shared = std::make_shared<std::vector<SaveLocation>>();
            ctx.nav.push(make_working("Save locations", "Reading the shared library...",
                [id, libraryId, shared](Model &m, std::string &e) { return carryover_read_save_locations(m, id, libraryId, *shared, e); },
                [id, name, libraryId, shared](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message("The shared library could not be read", problem, Tone::Bad)); return; }
                    c.nav.push(make_save_locations(id, name, libraryId, *shared));
                }));
        }

        // Carryover's "Suggest": the save locations the game database knows for the game, looked at on this device, each to use as the game's save folder here or to add as
        // a location of its own.
        void open_suggestions(Ctx &ctx, const std::string &id)
        {
            const GameEntry *g = ctx.model.find(id);
            if (!g || !g->location) { return; }
            const std::string name = g->recipe.name, steam = g->recipe.store_app_id, location = g->location->id;
            auto result = std::make_shared<SuggestResult>();
            ctx.nav.push(make_working("Suggest", "Looking...",
                [result, steam, name](Model &m, std::string &) { *result = suggest_saves(m, steam, name); return true; },
                [result, id, name, location](Ctx &c, bool, const std::string &)
                {
                    if (result->matched.empty()) { c.nav.push(make_message("Suggest", "No known save locations for \"" + name + "\". Choose the folder yourself.", Tone::Neutral)); return; }
                    if (result->suggestions.empty()) { c.nav.push(make_message("Known save locations for " + result->matched, "None that apply to this device.", Tone::Neutral)); return; }
                    c.nav.push(make_rows_screen("Known save locations for " + result->matched, [result, id, name, location](Ctx &c1)
                    {
                        std::vector<RowSpec> rows;
                        const double now = c1.model.plat.clock ? c1.model.plat.clock->now() : 0;
                        const std::string libraryId = carryover_enabled(c1.model) ? carryover_library_id(c1.model, id) : std::string();
                        for (const SaveSuggestion &s : result->suggestions)
                        {
                            rows.push_back({short_path(s.folder, 44) + (s.include.empty() ? std::string() : "  " + join_list(s.include)), suggestion_state(s, now), true, [s, id, name, location, libraryId](Ctx &c2)
                                {
                                    std::vector<std::string> items{"Use it as the save folder on this device"};
                                    if (!libraryId.empty()) { items.push_back("Add it as another save location"); }
                                    c2.nav.push(make_choice_list(name, s.folder, items, -1, [s, id, location, libraryId](Ctx &c3, int index)
                                    {
                                        if (index == 0) { open_save_folder_choice(c3, id, location, s.folder); return; }
                                        const size_t slash = s.folder.find_last_of('/');
                                        const std::string label = slash == std::string::npos || slash + 1 == s.folder.size() ? std::string("Saves") : s.folder.substr(slash + 1);
                                        // As Carryover writes them: a pattern may name files or folders, and its "*" stops at a "/", so what is inside a folder is a second pattern.
                                        std::vector<std::string> include;
                                        for (const std::string &p : s.include) { include.push_back(p); if (p.find_first_of("*?[") != std::string::npos) { include.push_back(p + "/**"); } }
                                        c3.nav.push(make_working("Save location", "Adding...",
                                            [id, libraryId, label, s, include](Model &m, std::string &e) { return carryover_add_save_location(m, id, libraryId, label, s.folder, e, include); },
                                            [label](Ctx &c4, bool ok, const std::string &problem)
                                            {
                                                if (!ok) { c4.nav.push(make_message("That did not work", problem, Tone::Bad)); return; }
                                                c4.model.revision++;
                                                c4.nav.pop();
                                                c4.nav.push(make_message("Added " + label, "Both save locations are synced from now on.", Tone::Good));
                                            }));
                                    }));
                                }});
                        }
                        rows.push_back({"From the Ludusavi manifest (PCGamingWiki).", "", false, nullptr});
                        return rows;
                    }));
                }));
        }

        // A game's Edit page, as Carryover's editor has it: a card for how this device launches the game (executable, arguments, and the advanced working directory and
        // process to wait for, environment variables) and one for where its saves are.
        std::unique_ptr<Screen> make_game_edit(const std::string &name, const std::string &id);

        // Carryover's link to the Steam store: what it is for is the cover, and finding the same game on another device whatever it is called there.
        void link_steam(Ctx &ctx, const std::string &id, const std::string &appId, const std::string &name)
        {
            const std::string libraryId = carryover_enabled(ctx.model) ? carryover_library_id(ctx.model, id) : std::string();
            ctx.nav.push(make_working("Steam", "Saving...",
                [id, libraryId, appId, name](Model &m, std::string &e) { return carryover_link_steam(m, id, libraryId, appId, name, e); },
                [id, appId](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message("That did not work", problem, Tone::Warn)); return; }
                    c.model.reload_recipes();
                    c.model.revision++;
                    if (!appId.empty()) { forget_cover(c.model, id); }   // another game's art, maybe
                    const GameEntry *g = c.model.find(id);
                    c.nav.pop();   // the page's title may carry the old name
                    c.nav.push(make_game_edit(g ? g->recipe.name : id, id));
                }));
        }

        void find_on_steam(Ctx &ctx, const std::string &id, const std::string &name)
        {
            auto found = std::make_shared<std::vector<SteamMatch>>();
            ctx.nav.push(make_working("Find on Steam", "Searching...",
                [found, name](Model &m, std::string &e) { return steam_search(*m.plat.http, name, *found, e); },
                [found, id](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message("Steam search failed", problem, Tone::Warn)); return; }
                    if (found->empty()) { c.nav.push(make_message("Find on Steam", "No match on Steam.", Tone::Neutral)); return; }
                    std::vector<std::string> items;
                    for (const SteamMatch &m : *found) { items.push_back(m.name + "  (" + m.app_id + ")"); }
                    c.nav.push(make_choice_list("Find on Steam", "The game is linked to the one you choose and takes its name.", items, -1,
                        [found, id](Ctx &c2, int index) { const SteamMatch &m = (*found)[static_cast<size_t>(index)]; link_steam(c2, id, m.app_id, m.name); }));
                }));
        }

        std::unique_ptr<Screen> make_game_edit(const std::string &name, const std::string &id)
        {
            return make_rows_screen("Edit " + name, [id](Ctx &ctx)
            {
                std::vector<RowSpec> rows;
                const GameEntry *g = ctx.model.find(id);
                if (!g || !g->location) { return rows; }
                const bool onSwitch = ctx.model.plat.id == "switch";
                const gss::carryover::LaunchConfig now = g->location->launch;
                const std::vector<std::string> processes = g->location->processes;
                auto shown = [](const std::string &text) { return text.empty() ? std::string("not set") : text; };
                const std::string current = g->recipe.name;
                rows.push_back({"Name", current, true, [id, current](Ctx &c)
                    {
                        c.nav.push(make_text_input("Name", current, 80, [id, current](Ctx &c1, const std::string &text)
                        {
                            const size_t first = text.find_first_not_of(" \t"), last = text.find_last_not_of(" \t");
                            const std::string name = first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
                            if (name.empty() || name == current) { return; }   // Carryover does not save a game without a name
                            const std::string libraryId = carryover_enabled(c1.model) ? carryover_library_id(c1.model, id) : std::string();
                            c1.nav.push(make_working("Name", "Saving...",
                                [id, libraryId, name](Model &m, std::string &e) { return carryover_rename_game(m, id, libraryId, name, e); },
                                [id, name](Ctx &c2, bool ok, const std::string &problem)
                                {
                                    if (!ok) { c2.nav.push(make_message("Not renamed", problem, Tone::Warn)); return; }
                                    c2.model.reload_recipes();
                                    c2.model.revision++;
                                    c2.model.add_log("Renamed to " + name);
                                    c2.nav.pop();   // the page's title carries the old name
                                    c2.nav.push(make_game_edit(name, id));
                                }));
                        }));
                    }});
                if (ctx.model.plat.http)
                {
                    const std::string steam = g->recipe.store_app_id;
                    rows.push_back({"Find on Steam", steam.empty() ? std::string("not linked") : "Steam app " + steam, true, [id, current, steam](Ctx &c)
                        {
                            if (steam.empty()) { find_on_steam(c, id, current); return; }
                            c.nav.push(make_choice_list(current, "Steam app " + steam, {"Find on Steam", "Unlink"}, -1, [id, current](Ctx &c1, int index)
                                {
                                    if (index == 0) { find_on_steam(c1, id, current); } else { link_steam(c1, id, "", ""); }
                                }));
                        }});
                }
                if (ctx.model.plat.http)
                {
                    const auto cover = ctx.model.covers.find(id);
                    const bool shown = cover != ctx.model.covers.end() && cover->second.image;
                    rows.push_back({"Cover", !shown ? "none" : cover->second.chosen ? "chosen" : "from Steam", true, [id](Ctx &c) { open_cover_choice(c, id); }});
                }
                // Asks for a line of text and stores it in the field `field` of the launch.
                auto ask = [id, now, processes](const std::string &title, std::string gss::carryover::LaunchConfig::*field)
                {
                    return [id, now, processes, title, field](Ctx &c)
                    {
                        c.nav.push(make_text_input(title, now.*field, 200, [id, now, processes, field](Ctx &c2, const std::string &text)
                        {
                            gss::carryover::LaunchConfig next = now;
                            next.*field = text;
                            save_launch(c2, id, next, processes);
                        }));
                    };
                };
                if (ctx.model.plat.launch_start)
                {
                    rows.push_back({"Launch on this device", ctx.model.device(), false, nullptr});
                    // What starts it now, in words: a console title by its id, or the automatic start of a console game whose save data this is.
                    std::string exeText = shown(now.exe);
                    if (now.exe.compare(0, 7, "switch:") == 0) { exeText = "console game or shortcut " + now.exe.substr(7); }
                    else if (now.exe.empty())
                    {
                        gss::LaunchSpec automatic;
                        std::string ignored;
                        if (launch_spec_for(ctx.model, *g, automatic, ignored)) { exeText = "automatic: console game " + automatic.exe.substr(automatic.exe.find(':') + 1); }
                    }
                    rows.push_back({"Executable", exeText, true, [id, now, processes, onSwitch](Ctx &c)
                        {
                            auto pickFile = [id, now, processes, onSwitch](Ctx &c1)
                            {
                                std::string start = c1.model.plat.browse_root;
                                const size_t slash = now.exe.find_last_of('/');
                                if (now.exe.compare(0, 7, "switch:") != 0 && slash != std::string::npos && slash > 0 && c1.model.plat.files && c1.model.plat.files->exists(now.exe.substr(0, slash))) { start = now.exe.substr(0, slash); }
                                else if (onSwitch && c1.model.plat.files && c1.model.plat.files->exists("sdmc:/switch")) { start = "sdmc:/switch"; }
                                c1.nav.push(make_file_picker(onSwitch ? "Choose the program" : "Choose the launch script", start, {onSwitch ? "nro" : "sh"},
                                    [id, now, processes, onSwitch](Ctx &c2, const std::string &file)
                                    {
                                        gss::carryover::LaunchConfig next = now;
                                        std::vector<std::string> names = processes;
                                        if (onSwitch) { next.exe = file; }
                                        else { script_launch(c2.model, file, next, names); }
                                        save_launch(c2, id, next, names);
                                    }));
                            };
                            if (!onSwitch) { pickFile(c); return; }
                            // A Switch starts two kinds of thing: a homebrew program (its .nro file) and anything the console itself starts (a game, or a shortcut on the HOME menu).
                            c.nav.push(make_choice_list("What starts this game", "A homebrew program is started from its file; a retail game or a HOME-menu shortcut is started by the console.",
                                {"A homebrew program (.nro file)", "A game or shortcut on the console"}, -1,
                                [id, now, processes, pickFile](Ctx &c1, int index)
                                {
                                    if (index == 0) { pickFile(c1); return; }
                                    c1.nav.push(std::make_unique<TitleWait>([id, now, processes](Ctx &c2, const TitleInfo &title)
                                    {
                                        gss::carryover::LaunchConfig next = now;
                                        next.exe = "switch:" + title.id;
                                        save_launch(c2, id, next, processes);
                                    }));
                                }));
                        }});
                    rows.push_back({"Arguments", shown(now.args), true, ask("Arguments", &gss::carryover::LaunchConfig::args)});
                    rows.push_back({"Working directory", now.work_dir.empty() ? "the executable's folder" : now.work_dir, true, ask("Working directory", &gss::carryover::LaunchConfig::work_dir)});
                    rows.push_back({"Wait for process", shown(now.wait_process), true, ask("Process to wait for (when the executable is a launcher that exits at once)", &gss::carryover::LaunchConfig::wait_process)});
                    // Environment variables, as Carryover's editor has them (a name and a value each; theirs is one KEY=value line per variable).
                    rows.push_back({"Environment variables", now.env.empty() ? std::string("none") : std::string(), false, nullptr});
                    for (const auto &[key, value] : now.env)
                    {
                        const std::string name = key;
                        rows.push_back({name, value.empty() ? std::string("(empty)") : value, true, [id, now, processes, name](Ctx &c)
                            {
                                c.nav.push(make_choice_list(name, "What to do with this variable.", {"Change its value", "Remove it"}, -1,
                                    [id, now, processes, name](Ctx &c1, int index)
                                    {
                                        if (index == 1)
                                        {
                                            gss::carryover::LaunchConfig next = now;
                                            next.env.erase(name);
                                            save_launch(c1, id, next, processes);
                                        }
                                        else if (index == 0)
                                        {
                                            const auto found = now.env.find(name);
                                            c1.nav.push(make_text_input(name, found == now.env.end() ? std::string() : found->second, 200,
                                                [id, now, processes, name](Ctx &c2, const std::string &text)
                                                {
                                                    gss::carryover::LaunchConfig next = now;
                                                    next.env[name] = text;
                                                    save_launch(c2, id, next, processes);
                                                }));
                                        }
                                    }));
                            }});
                    }
                    rows.push_back({"Add a variable", "", true, [id, now, processes](Ctx &c)
                        {
                            c.nav.push(make_text_input("Variable name", "", 60, [id, now, processes](Ctx &c1, const std::string &name)
                                {
                                    if (name.empty() || name.find('=') != std::string::npos) { c1.nav.push(make_message("Not a name", "A variable's name cannot be empty or hold an equals sign.", Tone::Warn)); return; }
                                    c1.nav.push(make_text_input(name, "", 200, [id, now, processes, name](Ctx &c2, const std::string &value)
                                        {
                                            gss::carryover::LaunchConfig next = now;
                                            next.env[name] = value;
                                            save_launch(c2, id, next, processes);
                                        }));
                                }));
                        }});
                    if (!now.empty())
                    {
                        rows.push_back({"Forget how it starts", "", true, [id](Ctx &c) { save_launch(c, id, gss::carryover::LaunchConfig{}, {}); }});
                    }
                }
                rows.push_back({"Saves", "", false, nullptr});
                rows.push_back({"Where its saves are on this device", g->root.empty() ? std::string("not chosen") : short_path(g->root, 40), true, [id](Ctx &c) { c.nav.push(make_add_game_for(id)); }});
                if (!ctx.model.gamedb_root().empty()) { rows.push_back({"Suggest", "known save locations of this game", true, [id](Ctx &c) { open_suggestions(c, id); }}); }
                if (carryover_enabled(ctx.model) && !carryover_library_id(ctx.model, id).empty())
                {
                    const std::string gameName = g->recipe.name;
                    rows.push_back({"Save locations", "names, filters, other devices", true, [id, gameName](Ctx &c) { open_save_locations(c, id, gameName); }});
                }
                return rows;
            });
        }

        class GamePage : public Screen
        {
            public:
                explicit GamePage(std::string id) : m_id(std::move(id)) {}
                std::string title(const Model &m) const override { const GameEntry *g = m.find(m_id); return g ? g->recipe.name : "Game"; }
                int header_height(const Metrics &) const override { return 0; }   // the hero runs from the very top
                bool animated() const override { return m_busy; }

                std::vector<Hint> hints(const Model &m) const override
                {
                    return {hint(m, Key::Accept, "Select"), hint(m, Key::Back, "Back"), hint(m, Key::Alt2, "Sync now")};
                }

                enum class Ctl { Back, Play, Sync, Edit, More, Resolve, Restore };
                struct Control { Ctl kind; Rect rect; };

                bool can_play(Ctx &ctx) const
                {
                    const GameEntry *game = ctx.model.find(m_id);
                    return game && play_can_launch(ctx.model, *game);
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    GameEntry *game = ctx.model.find(m_id);
                    if (!game) { return; }
                    const GameStatus &st = ctx.model.status_of(m_id);
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    const Size size = size_class(c);
                    m_busy = st.kind == StatusKind::Syncing || st.kind == StatusKind::Checking;
                    const int pad = f.m.u(size == Size::Small ? 12 : 28), gap = f.m.u(size == Size::Small ? 6 : 10);
                    const TextStyle nameStyle = size == Size::Small ? f.m.bold() : f.m.title();
                    const TextStyle btnStyle  = f.m.bold();
                    const int btnH = control_height(f, f.m.u(46), btnStyle);

                    // what is in the hero, to know how tall it is
                    const Image *image = cover_of(ctx.model, m_id);
                    const int backH = control_height(f, f.m.u(34), f.m.small());
                    const int statusH = c.line_height(f.m.small()) + f.m.u(8);
                    const int nameW0 = content.w - 2 * pad;
                    const int heroInner = pad / 2 + backH + gap + c.line_height(nameStyle) + gap + statusH + gap + btnH + pad;
                    const int heroH = std::max(heroInner, f.m.u(size == Size::Large ? 250 : 200));
                    const int coverH = heroH - 2 * pad, coverW = coverH * 2 / 3;
                    const int textX = pad + coverW + pad;
                    const int textW = content.w - textX - pad;
                    (void)nameW0;

                    std::vector<Control> controls;
                    // ---- laid out from the top, before scrolling ----
                    const Rect hero{0, 0, content.w, heroH};
                    const Rect backR{pad, pad / 2, c.text_width("Back", f.m.small()) + f.m.u(42), backH};
                    controls.push_back({Ctl::Back, backR});
                    const Rect coverR{pad, pad + backH / 2, coverW, coverH - backH / 2};
                    int y = pad / 2 + backH + gap;
                    const std::vector<std::string> nameLines = c.wrap(game->recipe.name, nameStyle, textW);
                    const int nameLineH = c.line_height(nameStyle);
                    const int nameLinesShown = std::min<int>(static_cast<int>(nameLines.size()), size == Size::Small ? 1 : 2);
                    const int nameY = y;
                    y += nameLinesShown * nameLineH + gap;
                    const int statusY = y;
                    y += statusH + gap;
                    int bx = textX;
                    const bool playable = can_play(ctx);
                    auto button = [&](Ctl kind, const std::string &label)
                    {
                        const int w = c.text_width(label, btnStyle) + f.m.u(size == Size::Small ? 22 : 34);
                        controls.push_back({kind, {bx, y, w, btnH}});
                        m_labels[kind] = label;
                        bx += w + f.m.u(8);
                    };
                    if (playable) { button(Ctl::Play, st.kind == StatusKind::Waiting ? "Playing" : "Play"); }
                    button(Ctl::Sync, st.kind == StatusKind::Conflict ? "Resolve" : m_busy ? "Syncing" : "Sync now");
                    button(Ctl::Edit, "Edit");
                    button(Ctl::More, "More");
                    int cy = heroH + gap + pad / 2;

                    // ---- the Saves card ----
                    const Rect savesCard{pad, cy, content.w - 2 * pad, 0};
                    const int innerPad = f.m.u(size == Size::Small ? 10 : 18);
                    const TextStyle h2 = f.m.bold();
                    const std::string sentence = st.kind == StatusKind::InSync ? "Local and cloud saves are identical."
                        : st.kind == StatusKind::Download ? "Cloud saves are newer: they will be downloaded."
                        : st.kind == StatusKind::Upload ? "Local saves are newer: they will be uploaded."
                        : st.kind == StatusKind::Conflict ? "Both changed since the last sync. Choose which to keep."
                        : game_line(st, now);
                    const int cardInnerW = savesCard.w - 2 * innerPad;
                    const int boxW = (cardInnerW - f.m.u(10)) / 2;
                    const std::string local = st.local_line.empty() ? "Looking..." : st.local_line;
                    const std::string cloud = st.cloud_line.empty() ? "Looking..." : st.cloud_line;
                    const int boxTextW = boxW - f.m.u(20);
                    const int lineS = c.line_height(f.m.small());
                    const int localLines = std::min<int>(4, static_cast<int>(c.wrap(local, f.m.small(), boxTextW).size()));
                    const int cloudLines = std::min<int>(4, static_cast<int>(c.wrap(cloud, f.m.small(), boxTextW).size()));
                    const int boxH = f.m.u(10) * 2 + c.line_height(f.m.bold()) + f.m.u(4) + std::max(localLines, cloudLines) * lineS;
                    const std::string kept = st.kind == StatusKind::Syncing ? std::string() : game_kind_text(ctx.model, *game);
                    const std::string where = game->root.compare(0, 7, "nxsave:") == 0 ? "This game's save data on this console" : short_path(game->root, 72);
                    const int sentenceLines = static_cast<int>(c.wrap(sentence, f.m.body(), cardInnerW).size());
                    int savesH = innerPad + c.line_height(h2) + f.m.u(6) + sentenceLines * c.line_height(f.m.body()) + f.m.u(8) + boxH + f.m.u(8) + lineS + (kept.empty() ? 0 : lineS + f.m.u(2)) + innerPad;
                    const bool conflict = st.kind == StatusKind::Conflict;
                    int resolveY = 0;
                    if (conflict) { resolveY = savesH - innerPad; savesH += btnH + f.m.u(8); }
                    const Rect savesR{pad, cy, content.w - 2 * pad, savesH};
                    if (conflict) { controls.push_back({Ctl::Resolve, {savesR.x + innerPad, savesR.y + resolveY, c.text_width("Choose which to keep", btnStyle) + f.m.u(40), btnH}}); }
                    cy += savesH + gap;

                    // ---- the Backups card ----
                    const int kept_backups = ctx.model.keep();
                    const std::string backupsText = !carryover_enabled(ctx.model) ? "Older saves are kept on Drive. Restore one if a sync ever replaced a save you wanted."
                        : kept_backups <= 0 ? "Cloud backups are off. A copy of this device's saves is kept here before a download replaces them."
                        : kept_backups == 1 ? "Cloud backups are on: the last backup is kept."
                        : "Cloud backups are on: the last " + std::to_string(kept_backups) + " backups are kept.";
                    const int backLines = static_cast<int>(c.wrap(backupsText, f.m.body(), cardInnerW).size());
                    const int backupsH = innerPad + c.line_height(h2) + f.m.u(6) + backLines * c.line_height(f.m.body()) + f.m.u(8) + btnH + innerPad;
                    const Rect backupsR{pad, cy, content.w - 2 * pad, backupsH};
                    controls.push_back({Ctl::Restore, {backupsR.x + innerPad, backupsR.bottom() - innerPad - btnH, c.text_width("Restore an older save", btnStyle) + f.m.u(40), btnH}});
                    cy += backupsH + pad;
                    const int pageH = cy;

                    // ---- keep the control with the cursor in view ----
                    m_rects.clear();
                    for (const Control &ctl : controls) { m_rects[ctl.kind] = ctl.rect; }
                    clamp_cursor(ctx);
                    const Rect focusRect = m_rects[current(ctx)];
                    if (m_row > 0)
                    {
                        const int top = focusRect.y - gap, bottom = focusRect.bottom() + gap;
                        if (top < m_scroll) { m_scroll = top; }
                        if (bottom > m_scroll + content.h) { m_scroll = bottom - content.h; }
                    }
                    else { m_scroll = 0; }
                    m_scroll = std::max(0, std::min(m_scroll, std::max(0, pageH - content.h)));
                    const int dy = content.y - m_scroll;
                    auto at = [&](Rect r) { r.x += content.x; r.y += dy; return r; };

                    // ---- draw ----
                    c.push_clip(content);
                    const Color tint = image && !image->empty() ? image->average() : name_color(game->recipe.name);
                    const Color heroColor(static_cast<uint8_t>(tint.r / 3 + f.theme.background.r * 2 / 3), static_cast<uint8_t>(tint.g / 3 + f.theme.background.g * 2 / 3), static_cast<uint8_t>(tint.b / 3 + f.theme.background.b * 2 / 3));
                    c.fill(at(hero), heroColor);
                    draw_poster(c, at(coverR), image, game->recipe.name, TextStyle{true, std::max(f.m.u(48), coverW / 3)}, f.m.u(8));
                    // Back
                    {
                        const Rect r = at(backR);
                        const bool focused = current(ctx) == Ctl::Back;
                        c.fill_round(r, r.h / 2, f.theme.panel.with_alpha(200));
                        if (focused) { c.stroke_round(r, r.h / 2, std::max(2, f.m.u(3)), f.theme.accent); }
                        {   // a left-pointing chevron
                            const float mx = static_cast<float>(r.x + f.m.u(16)), my = static_cast<float>(r.y + r.h / 2), a = static_cast<float>(f.m.u(6));
                            c.line(mx + a / 2, my - a, mx - a / 2, my, std::max(1.5f, static_cast<float>(f.m.u(3))), f.theme.text);
                            c.line(mx - a / 2, my, mx + a / 2, my + a, std::max(1.5f, static_cast<float>(f.m.u(3))), f.theme.text);
                        }
                        c.text(r.x + f.m.u(32), r.y + (r.h - lineS) / 2, "Back", f.m.small(), f.theme.text);
                        f.hit(r, static_cast<int>(Ctl::Back));
                    }
                    for (int i = 0; i < nameLinesShown; ++i)
                    {
                        std::string line = nameLines[static_cast<size_t>(i)];
                        if (i == nameLinesShown - 1 && static_cast<int>(nameLines.size()) > nameLinesShown) { line += " " + nameLines[static_cast<size_t>(i) + 1]; }
                        c.text(textX, dy + nameY + i * nameLineH, c.fit(line, nameStyle, textW), nameStyle, f.theme.text);
                    }
                    {
                        const Badge badge = status_badge(st.kind);
                        const int sy = dy + statusY + statusH / 2;
                        const int w = draw_pill(f, textX, sy, badge.text, badge.tone);
                        const bool known = st.kind != StatusKind::Unknown && st.kind != StatusKind::Checking;
                        std::string last = st.cloud_time > 0 ? "Last save: " + ago_text(now, st.cloud_time) + (st.cloud_device.empty() ? "" : " (" + st.cloud_device + ")")
                                                                   : known ? std::string("Last save: not known yet") : std::string("Looking at Drive and this device...");
                        if (st.stale) { last += last.empty() ? "Checking Drive..." : "  -  checking Drive..."; }
                        c.text(textX + w + f.m.u(10), sy - lineS / 2, c.fit(last, f.m.small(), content.w - textX - w - f.m.u(10) - pad), f.m.small(), f.theme.text_dim);
                        if (m_busy) { draw_spinner(f, content.w - pad - f.m.u(14), sy, f.m.u(28)); }
                    }
                    for (const Control &ctl : controls)
                    {
                        if (ctl.kind == Ctl::Back) { continue; }
                        const Rect r = at(ctl.rect);
                        const bool focused = current(ctx) == ctl.kind;
                        Tone tone = Tone::Neutral;
                        std::string label;
                        if (ctl.kind == Ctl::Play) { tone = Tone::Accent; label = m_labels[ctl.kind]; }
                        else if (ctl.kind == Ctl::Sync) { tone = st.kind == StatusKind::Conflict ? Tone::Warn : playable ? Tone::Neutral : Tone::Accent; label = m_labels[ctl.kind]; }
                        else if (ctl.kind == Ctl::Edit || ctl.kind == Ctl::More) { label = m_labels[ctl.kind]; }
                        else if (ctl.kind == Ctl::Resolve) { tone = Tone::Warn; label = "Choose which to keep"; }
                        else { label = "Restore an older save"; }
                        draw_button(f, r, label, focused, tone, !(ctl.kind == Ctl::Play && st.kind == StatusKind::Waiting));
                        f.hit(r, static_cast<int>(ctl.kind));
                    }
                    // Saves card
                    {
                        const Rect r = at(savesR);
                        draw_card(f, r, false);
                        int ty = r.y + innerPad;
                        c.text(r.x + innerPad, ty, "Saves", h2, f.theme.text);
                        ty += c.line_height(h2) + f.m.u(6);
                        ty += c.text_wrapped({r.x + innerPad, ty, cardInnerW, sentenceLines * c.line_height(f.m.body())}, sentence, f.m.body(), conflict ? f.theme.warn : f.theme.text, 3) + f.m.u(8);
                        auto box = [&](int x, const std::string &name, const std::string &text, bool newer)
                        {
                            const Rect b{x, ty, boxW, boxH};
                            c.fill_round(b, f.m.u(8), f.theme.background);
                            c.stroke_round(b, f.m.u(8), 1, f.theme.line);
                            c.text(b.x + f.m.u(10), b.y + f.m.u(10), name, f.m.bold(), f.theme.text);
                            if (newer) { draw_badge(f, b.right() - f.m.u(8), b.y + f.m.u(10) + c.line_height(f.m.bold()) / 2, "Newer", Tone::Good); }
                            c.text_wrapped({b.x + f.m.u(10), b.y + f.m.u(10) + c.line_height(f.m.bold()) + f.m.u(4), boxTextW, 4 * lineS}, text, f.m.small(), f.theme.text_dim, 4);
                        };
                        box(r.x + innerPad, "This device", local, st.kind == StatusKind::Upload);
                        box(r.x + innerPad + boxW + f.m.u(10), ctx.model.plat.cloud->name(), cloud, st.kind == StatusKind::Download);
                        ty += boxH + f.m.u(8);
                        c.text(r.x + innerPad, ty, c.fit(where, f.m.small(), cardInnerW), f.m.small(), f.theme.text_dim);
                        ty += lineS + f.m.u(2);
                        if (!kept.empty()) { c.text(r.x + innerPad, ty, c.fit(kept, f.m.small(), cardInnerW), f.m.small(), f.theme.text_dim); }
                    }
                    // Backups card
                    {
                        const Rect r = at(backupsR);
                        draw_card(f, r, false);
                        c.text(r.x + innerPad, r.y + innerPad, "Backups", h2, f.theme.text);
                        c.text_wrapped({r.x + innerPad, r.y + innerPad + c.line_height(h2) + f.m.u(6), cardInnerW, backLines * c.line_height(f.m.body())}, backupsText, f.m.body(), f.theme.text_dim, 4);
                    }
                    c.pop_clip();
                    draw_scrollbar(f, {content.right() - f.m.u(8), content.y + f.m.u(6), std::max(3, f.m.u(5)), content.h - f.m.u(12)}, pageH, content.h, m_scroll);
                }

                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::Back) { ctx.nav.pop(); return; }
                    if (k == Key::Alt2) { sync_now(ctx); return; }
                    clamp_cursor(ctx);
                    const auto rows = rows_of(ctx);
                    const int nRows = static_cast<int>(rows.size());
                    if (k == Key::Up) { m_row = std::max(0, m_row - 1); m_col = std::min(m_col, static_cast<int>(rows[static_cast<size_t>(m_row)].size()) - 1); }
                    else if (k == Key::Down) { m_row = std::min(nRows - 1, m_row + 1); m_col = m_row == 1 ? 0 : std::min(m_col, static_cast<int>(rows[static_cast<size_t>(m_row)].size()) - 1); }
                    else if (k == Key::Left) { m_col = std::max(0, m_col - 1); }
                    else if (k == Key::Right) { m_col = std::min(static_cast<int>(rows[static_cast<size_t>(m_row)].size()) - 1, m_col + 1); }
                    else if (k == Key::Accept) { run(ctx, current(ctx)); }
                    ctx.model.dirty = true;
                }

                void hit(Ctx &ctx, int id) override { run(ctx, static_cast<Ctl>(id)); }

            private:
                // The controls in rows: Back; the buttons under the name; Resolve (only in a conflict); Restore. The cursor is a row and a place in it. Which controls there are
                // comes from the model, not from a draw, so a key press needs nothing drawn first.
                std::vector<std::vector<Ctl>> rows_of(Ctx &ctx) const
                {
                    std::vector<std::vector<Ctl>> rows{{Ctl::Back}};
                    std::vector<Ctl> buttons;
                    if (can_play(ctx)) { buttons.push_back(Ctl::Play); }
                    buttons.push_back(Ctl::Sync); buttons.push_back(Ctl::Edit); buttons.push_back(Ctl::More);
                    rows.push_back(buttons);
                    if (ctx.model.status_of(m_id).kind == StatusKind::Conflict) { rows.push_back({Ctl::Resolve}); }
                    rows.push_back({Ctl::Restore});
                    return rows;
                }

                void clamp_cursor(Ctx &ctx)
                {
                    const auto rows = rows_of(ctx);
                    m_row = std::max(0, std::min(m_row, static_cast<int>(rows.size()) - 1));
                    m_col = std::max(0, std::min(m_col, static_cast<int>(rows[static_cast<size_t>(m_row)].size()) - 1));
                }

                Ctl current(Ctx &ctx) const
                {
                    const auto rows = rows_of(ctx);
                    const int row = std::max(0, std::min(m_row, static_cast<int>(rows.size()) - 1));
                    const int col = std::max(0, std::min(m_col, static_cast<int>(rows[static_cast<size_t>(row)].size()) - 1));
                    return rows[static_cast<size_t>(row)][static_cast<size_t>(col)];
                }

                void sync_now(Ctx &ctx)
                {
                    if (ctx.model.status_of(m_id).kind == StatusKind::Conflict) { ctx.nav.push(make_sync(m_id)); }
                    else { ctx.auto_sync.sync_game_now(m_id); }
                }

                void run(Ctx &ctx, Ctl kind)
                {
                    GameEntry *game = ctx.model.find(m_id);
                    if (!game) { return; }
                    switch (kind)
                    {
                        case Ctl::Back: ctx.nav.pop(); break;
                        case Ctl::Play: if (ctx.model.status_of(m_id).kind != StatusKind::Waiting) { ctx.nav.push(make_play(m_id)); } break;
                        case Ctl::Sync: sync_now(ctx); break;
                        case Ctl::Resolve: ctx.nav.push(make_sync(m_id)); break;
                        case Ctl::Edit: ctx.nav.push(make_game_edit(game->recipe.name, m_id)); break;   // as Carryover's editor: how it starts here, and where its saves are
                        case Ctl::Restore: ctx.nav.push(make_versions(m_id)); break;
                        case Ctl::More: more(ctx, *game); break;
                    }
                }

                void more(Ctx &ctx, const GameEntry &game)
                {
                    std::vector<std::string> items;
                    const bool carry = carryover_enabled(ctx.model);
                    if (carry) { items.push_back("Where its saves go"); }
                    items.push_back("Stop syncing this game");
                    const std::string libraryId = carry ? carryover_library_id(ctx.model, m_id) : std::string();
                    if (!libraryId.empty()) { items.push_back("Delete from library..."); }
                    const std::string id = m_id, name = game.recipe.name;
                    ctx.nav.push(make_choice_list(name, "More", items, -1, [this, id, name, carry, libraryId](Ctx &c, int index)
                    {
                        const GameEntry *g = c.model.find(id);
                        if (!g) { return; }
                        if (carry && index == 0) { open_group_choice(c, *g); return; }
                        if (!libraryId.empty() && index == (carry ? 2 : 1)) { open_delete_from_library(c, id, name, libraryId); return; }
                        c.nav.push(make_dialog("Stop syncing " + name + "?", "Nothing is deleted: the saves on this device and on Drive stay exactly as they are. This game just stops being kept up to date until you add it again.",
                                               {{"Keep syncing", Tone::Neutral}, {"Stop syncing", Tone::Bad}},
                                               [id](Ctx &c2, int choice) { if (choice == 1) { c2.model.remove_game(id); c2.model.revision++; c2.nav.pop(); } }, Tone::Warn));
                    }));
                }

                // Which cloud folder this game's saves on this device go to. Moving only changes where this device looks; nothing on Drive is deleted.
                void open_group_choice(Ctx &ctx, const GameEntry &game)
                {
                    const std::string current = carryover_group_choice(ctx.model, m_id);
                    const bool pcByDefault = game.location && gss::carryover::group_for(*game.location) == gss::carryover::Group::PcCompatible;
                    const int index = current == "emulation" ? 1 : current == "pc" ? 0 : (pcByDefault ? 0 : 1);
                    const std::string id = m_id;
                    ctx.nav.push(make_choice_list("Where " + game.recipe.name + " saves go",
                        "Shared with the PC's save: the same save as the PC version of the game, converted here if its form differs. Kept as this system's own saves: a separate copy, shared only with other devices that keep it the same way (an emulator, or another console). Changing this does not delete anything on Drive.",
                        {"Shared with the PC's save", "Kept as this system's own saves"}, index,
                        [id](Ctx &c, int chosen) { carryover_set_group_choice(c.model, id, chosen == 0 ? "pc" : "emulation"); c.auto_sync.sync_game_now(id); }));
                }

                std::string m_id;
                int m_row{0}, m_col{0}, m_scroll{0};
                bool m_busy{false};
                std::map<Ctl, Rect> m_rects;
                std::map<Ctl, std::string> m_labels;
        };
    } // namespace

    std::unique_ptr<Screen> make_game(const std::string &id) { return std::make_unique<GamePage>(id); }

    // Carryover's Delete game: the game goes to the trash on every device (its settings are kept for 30 days) and leaves this device's list; or, as its "Also delete its
    // cloud saves and backups" tick, it is deleted for good with them. The saves on this device are not touched.
    void open_delete_from_library(Ctx &ctx, const std::string &id, const std::string &name, const std::string &libraryId)
    {
        ctx.nav.push(make_choice_list("Delete " + name, "Deleting changes the shared library, so it is gone from every device.",
            {"Move to the trash (restore it within 30 days; cloud saves and backups are kept)", "Delete it for good, with its cloud saves and backups"}, -1,
            [id, name, libraryId](Ctx &c, int what)
            {
                const bool forever = what == 1;
                c.nav.push(make_dialog(forever ? "Delete permanently" : "Delete game",
                    forever ? "Delete " + name + " permanently on all devices, with its cloud saves and backups (for every emulator too)? It can't be restored."
                            : "Move " + name + " to the trash on all devices? You can restore it from the Trash page in Settings. Cloud saves and backups are kept.",
                    {{"Cancel", Tone::Neutral}, {forever ? "Delete permanently" : "Move to trash", Tone::Bad}},
                    [id, name, libraryId, forever](Ctx &c2, int choice)
                    {
                        if (choice != 1) { return; }
                        c2.nav.push(make_working(forever ? "Delete permanently" : "Delete game", forever ? "Deleting " + name + "..." : "Moving " + name + " to the trash...",
                            [libraryId, forever](Model &m, std::string &error) { return forever ? carryover_delete_game_forever(m, libraryId, true, error) : carryover_trash_game(m, libraryId, error); },
                            [id, name, forever](Ctx &c3, bool ok, const std::string &problem)
                            {
                                if (!ok) { c3.nav.push(make_message("That did not work", problem, Tone::Bad)); return; }
                                if (!id.empty()) { c3.model.remove_game(id); }
                                c3.model.shared_wanted = true;
                                c3.model.revision++;
                                c3.nav.pop();   // the game's own page
                                c3.nav.push(make_message(forever ? "Deleted" : "Moved to the trash",
                                    forever ? name + " is deleted for good, with its cloud saves and backups." : name + " is in the trash on all devices. Restore it from Settings > Trash within 30 days.", Tone::Good));
                            }));
                    }, Tone::Warn, 0));
            }));
    }
} // namespace gssui
