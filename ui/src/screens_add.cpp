#include "carryover_ui.hpp"
#include "chrome.hpp"
#include "gamedb_ui.hpp"
#include "nav.hpp"
#include "play.hpp"
#include "shared_games.hpp"
#include "titles_ui.hpp"

#include "gss/layout.hpp"
#include "gss/snapshot.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <map>
#include <memory>
#include <mutex>

namespace gssui
{
    namespace
    {
        std::string last_part(const std::string &path)
        {
            std::string p = path;
            while (p.size() > 1 && p.back() == '/') { p.pop_back(); }
            const size_t slash = p.find_last_of('/');
            return slash == std::string::npos ? p : p.substr(slash + 1);
        }

        struct InfoShared
        {
            std::mutex mutex;
            bool finished{false};
            std::string text;
            std::vector<gss::carryover::Elsewhere> others;   // where the other devices keep this game's saves
            std::vector<std::string> found;                  // folders of the same name here
            std::map<std::string, int> counts;               // save files in each folder offered
            std::set<std::string> known;                     // the ones the game database says (Carryover's suggestions)
        };

        // Where the folder picker opens: the last folder used, else the first place this device keeps programs' own data (a Switch's sdmc:/switch, a handheld's ports folder) if
        // it is there, else the top.
        std::string picker_start(const Model &model)
        {
            if (!model.last_folder().empty()) { return model.last_folder(); }
            for (const std::string &root : model.plat.save_search_roots) { if (model.plat.files && model.plat.files->exists(root)) { return root; } }
            return model.plat.browse_root;
        }

        /// Previews a folder and, if the user agrees, adds the game. Used by both ways of adding.
        void confirm_add(Ctx &ctx, const std::string &gameId, const std::string &locationId, const std::string &root)
        {
            GameEntry *game = ctx.model.find(gameId);
            if (!game) { return; }
            const gss::Location *location = game->recipe.find_location(locationId);
            gss::Snapshot preview;
            std::string error;
            if (location) { gss::take_snapshot(*ctx.model.plat.files, root, location->include, location->exclude, preview, error); }
            const bool consoleSave = root.compare(0, 7, "nxsave:") == 0;
            std::string body = consoleSave ? std::string("This game's save data on this console\n") : "Folder: " + root + "\n";
            Tone tone = Tone::Neutral;
            if (!ctx.model.plat.files->exists(root)) { body += "This folder does not exist yet. If Drive already has saves for this game, the first sync will create it."; tone = Tone::Warn; }
            else if (preview.files.empty()) { body += "No saves are in this folder yet. That is fine if you have not played here yet; the first sync can bring them from Drive."; }
            else { body += std::to_string(preview.files.size()) + " files, " + size_text(preview.total_bytes) + " will be synced."; }
            // How it is kept, so there is no surprise about who else gets this save: decided by what is known about the game, and changeable later from its screen.
            if (location)
            {
                std::string group = location->group;
                if (group.empty()) { group = consoleSave || !location->emulator.empty() ? "emulation" : "pc"; }
                if (group == "pc") { body += "\nKept as the PC game's save: shared with the PC version and with other devices' copies."; }
                else if (!location->emulator.empty()) { body += "\nKept as " + location->emulator + "'s save: shared with " + location->emulator + " on your other devices."; }
                else { body += "\nKept as this console's own copy: shared with other Switch emulators (Eden, Ryujinx), not with the PC version."; }
            }
            if (preview.total_bytes > 20ull * 1024 * 1024) { body += "\nThat is a lot of data for a save folder. Check that this is the right folder."; tone = Tone::Warn; }
            const std::string id = gameId, loc = locationId, folder = root, name = game->recipe.name;
            ctx.nav.push(make_dialog("Add " + name + "?", body, {{"Cancel", Tone::Neutral}, {"Add game", Tone::Good}},
                [id, loc, folder, name](Ctx &c, int choice)
                {
                    if (choice != 1) { return; }
                    const GameEntry *before = c.model.find(id);
                    const bool existing = before && before->added;
                    c.model.set_root(id, loc, folder);
                    c.model.revision++;
                    c.model.add_log((existing ? "Changed the save location of " : "Added ") + name + " to " + folder + " (" + loc + ")");
                    // A new game ends on the main screen. Some routes (a title or program picked first, a name searched for) have two Add screens stacked, so closing one left
                    // the player still adding. A changed save folder goes back to the game it was changed from.
                    if (existing) { c.nav.pop(); }
                    else { c.nav.pop_to_root(); }
                    c.nav.push(make_message(existing ? "Changed " + name : "Added " + name, existing ? "The new location will be checked now." : "It will be checked now, and its save synced if that is needed. Open it from the list to see how it went.", Tone::Good));
                }, tone));
        }

        class AddGame : public Screen
        {
            public:
                AddGame() = default;
                /// Starts at "where are the saves" for a game that is already added (Back leaves the screen).
                explicit AddGame(const std::string &gameId) : m_state(State::Place), m_gameId(gameId), m_direct(true), m_pendingStart(true) {}
                /// Sets up a game of the shared library: which game it is is known, so it asks how it starts here, then where its saves are.
                explicit AddGame(const LibraryChoice &known) : m_known(std::make_shared<LibraryChoice>(known)) { m_libStarted = true; m_gameName = known.name; }

                std::string title(const Model &m) const override { const GameEntry *g = m.find(m_gameId); return m_known ? "Set up " + m_known->name : m_state == State::Pick || !g ? "Add a game" : g->recipe.name; }
                bool animated() const override { return (m_state == State::Place && !m_info_done) || (m_state == State::Pick && (m_libLoading || m_titlesLoading)); }
                void update(Ctx &ctx, float) override
                {
                    // The look at Drive and at this device for the game just chosen, as soon as the worker is free.
                    if (m_state == State::Place && m_pendingStart && !ctx.worker.busy())
                    {
                        m_pendingStart = false;
                        if (const GameEntry *game = ctx.model.find(m_gameId)) { m_gameName = game->recipe.name; }
                        start_info(ctx);
                    }
                    poll_titles(ctx);
                    // In Carryover's layout the games to add come first from the shared library: the ones other devices have set up and this one has not.
                    if (m_state != State::Pick || !carryover_enabled(ctx.model)) { return; }
                    if (!m_libStarted && !ctx.worker.busy())
                    {
                        m_libStarted = true; m_libLoading = true; m_libError.clear();
                        m_lib = std::make_shared<LibShared>();
                        Model *model = &ctx.model;
                        auto shared  = m_lib;
                        ctx.worker.start([model, shared, added = added_games(ctx.model)]()
                        {
                            std::vector<LibraryChoice> rows;
                            std::string problem, error;
                            bool ok = false;
                            if (!model->plat.cloud->ready(problem)) { error = problem; }
                            else if (!model->plat.cloud->signed_in()) { error = "Sign in to Drive from the home screen to see your shared library."; }
                            else if (auto cloud = model->open_cloud(problem)) { ok = carryover_library_choices(*model, *cloud, added, rows, error); }
                            else { error = problem; }
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->ok = ok; shared->error = error; shared->rows = std::move(rows); shared->finished = true;
                        });
                    }
                    if (m_lib)
                    {
                        std::lock_guard<std::mutex> lock(m_lib->mutex);
                        if (m_lib->finished)
                        {
                            m_libLoading = false;
                            if (m_lib->ok) { m_choices = std::move(m_lib->rows); } else { m_libError = m_lib->error; }
                            m_lib.reset();
                            ctx.model.dirty = true;
                        }
                    }
                }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Accept, "Select"), hint(m, Key::Back, "Back")}; }

                struct PickRow { std::string id, name, sub; bool other; bool search{false}; int lib{-1}; bool loading{false}; bool problem{false}; bool titles{false}; bool homebrew{false}; bool rom{false}; int door{0}; };

                static PickRow saves_only() { return {"", "Only its saves", "Choose its save folder now; how it starts can be set later on its Edit page", false, false, -1, false, false, false, false, false, 4}; }

                std::vector<PickRow> pick_rows(Ctx &ctx) const
                {
                    std::vector<PickRow> rows;
                    if (ctx.model.plat.list_titles)
                    {
                        // A console starts with how the game starts, and nothing else: from the console's own menu (an installed game, or a homebrew program's shortcut), a
                        // homebrew program file on the SD card, or a game file (ROM) played in an emulator. Where its saves are comes next.
                        const bool asking = m_titlesLoading;
                        PickRow menu{"", "From the Switch menu", asking ? "Asking the console..." : "An installed game, or a homebrew program's shortcut on the HOME menu", false, false, -1, asking, false, true};
                        PickRow program{"", "A homebrew program", "A program file (.nro) on the SD card, started from here", false, false, -1, false, false, false, true};
                        PickRow rom{"", "A game file in an emulator", "A ROM you play through an emulator such as RetroArch", false, false, -1, false, false, false, false, true};
                        rows.push_back(menu);
                        rows.push_back(program);
                        rows.push_back(rom);
                        if (m_known) { rows.push_back(saves_only()); }
                        return rows;
                    }
                    if (!ctx.model.plat.port_script_dirs.empty())
                    {
                        // A handheld starts the same way: how does the game start? A port the frontend has (PortMaster), a program or script, or a game file (ROM) in one of its systems.
                        rows.push_back({"", "A port from PortMaster", "A game installed through PortMaster, started by its launch script", false, false, -1, false, false, false, false, false, 1});
                        rows.push_back({"", "A program or script", "Any program or script on the card, started from here", false, false, -1, false, false, false, false, false, 2});
                        rows.push_back({"", "A game file in an emulator", "A ROM: its system, launcher and save folder are worked out from where it is", false, false, -1, false, false, false, false, false, 3});
                        if (m_known) { rows.push_back(saves_only()); }
                        return rows;
                    }
                    if (carryover_enabled(ctx.model))
                    {
                        if (m_libLoading) { rows.push_back({"", "Your shared library", "Checking Google Drive...", false, false, -1, true, false}); }
                        else if (!m_libError.empty()) { rows.push_back({"", "Your shared library could not be read", m_libError + "  (select to try again)", false, false, -1, false, true}); }
                        for (size_t i = 0; i < m_choices.size(); ++i)
                        {
                            const LibraryChoice &c = m_choices[i];
                            rows.push_back({"", c.emulator_name.empty() ? c.name : c.name + "  -  " + c.emulator_name, c.where + (c.emulator_name.empty() ? "  -  shared with the PC's save" : "  -  kept as " + c.emulator_name + " saves"), false, false, static_cast<int>(i)});
                        }
                    }
                    for (const GameEntry &g : ctx.model.games)
                    {
                        if (g.added || !g.location) { continue; }
                        if (covered_by_library(g)) { continue; }
                        // A game whose save is the console's own save data is in "Games on this console" already.
                        if (ctx.model.plat.list_titles && std::any_of(g.location->paths.begin(), g.location->paths.end(), [](const std::string &p) { return p.compare(0, 7, "nxsave:") == 0; })) { continue; }   // the library's row for this game adds it, with this recipe's help
                        rows.push_back({g.recipe.id, g.recipe.name, g.supported ? g.location->app : "Not supported on this device yet", false});
                    }
                    if (!ctx.model.gamedb_root().empty()) { rows.push_back({"", "Search all games", "Find any game by name", false, true}); }
                    rows.push_back({"", "Other game", "Choose its save folder yourself", true});
                    return rows;
                }

                // ---- the games installed on a console ----
                struct TitlesShared
                {
                    std::mutex mutex;
                    bool finished{false}, ok{false};
                    std::string error;
                    std::vector<TitleInfo> titles;
                };
                void list_installed_titles(Ctx &ctx)
                {
                    if (m_titlesLoading || ctx.worker.busy()) { return; }
                    m_titlesLoading = true;
                    m_titles = std::make_shared<TitlesShared>();
                    Model *model = &ctx.model;
                    auto shared  = m_titles;
                    ctx.worker.start([model, shared]()
                    {
                        std::vector<TitleInfo> titles;
                        std::string error;
                        const bool ok = model->plat.list_titles && model->plat.list_titles(titles, error);
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->ok = ok; shared->error = error; shared->titles = std::move(titles); shared->finished = true;
                    });
                }
                void poll_titles(Ctx &ctx)
                {
                    if (!m_titles) { return; }
                    bool ok = false;
                    std::string error;
                    std::vector<TitleInfo> titles;
                    {
                        std::lock_guard<std::mutex> lock(m_titles->mutex);
                        if (!m_titles->finished) { return; }
                        ok = m_titles->ok; error = m_titles->error; titles = std::move(m_titles->titles);
                    }
                    m_titles.reset();
                    m_titlesLoading = false;
                    ctx.model.dirty = true;
                    if (!ok)
                    {
                        ctx.nav.push(make_message("The console would not list its games", error.empty() ? std::string("Try again in a moment.") : error, Tone::Warn));
                        return;
                    }
                    std::vector<TitleInfo> rest = titles_to_add(ctx.model, titles);
                    if (rest.empty()) { ctx.nav.push(make_message("Nothing to add", titles.empty() ? "The console did not list any games." : "Every game installed here is already added.", Tone::Neutral)); return; }
                    // Games first, then the shortcuts homebrew tools put on the HOME menu; each by name.
                    const Model *model = &ctx.model;
                    std::stable_partition(rest.begin(), rest.end(), [model](const TitleInfo &t) { return !title_is_shortcut(*model, t); });
                    std::vector<std::string> names;
                    for (const TitleInfo &t : rest)
                    {
                        const std::string hint = title_hint(ctx.model, t.id);
                        const bool shortcut = title_is_shortcut(ctx.model, t);
                        names.push_back(t.name + (shortcut ? "  -  shortcut" : hint.empty() ? std::string() : "  -  " + hint));
                    }
                    ctx.nav.push(make_choice_list("From the Switch menu", "Choose a game, or the shortcut of a homebrew program. Shortcuts are listed after the games.", names, -1,
                        [this, rest](Ctx &c, int index)
                        {
                            if (index < 0 || index >= static_cast<int>(rest.size())) { return; }
                            title_chosen(c, rest[static_cast<size_t>(index)]);
                        }));
                }

                // The way it starts is chosen; now where its saves are: the console's own save data, or a folder on the SD card.
                void title_chosen(Ctx &ctx, const TitleInfo &title)
                {
                    const bool shortcut = title_is_shortcut(ctx.model, title);
                    std::string known;
                    bool added = false;
                    const bool recipeKnows = title_recipe(ctx.model, title.id, known, added);
                    // A recipe that maps this title to the PC's save (Stardew) or to a program's folder already says where the saves are.
                    ctx.nav.push(make_choice_list(title.name, "Where does it keep its saves?", {"The console's own save data", "A folder on the SD card"}, shortcut ? 1 : 0,
                        [this, title, shortcut, recipeKnows](Ctx &c, int index)
                        {
                            if (index == 0)
                            {
                                std::string error;
                                // A shortcut whose recipe is for a folder is not a game with save data: the answer for it is the folder.
                                const std::string id = recipe_from_title(c.model, title, error);
                                if (id.empty()) { c.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                                if (m_known) { carryover_link_game(c.model, id, m_known->game_id); }
                                const GameEntry *g = c.model.find(id);
                                if (!g || !g->location) { return; }
                                confirm_add(c, id, g->location->id, g->location->paths.empty() ? std::string() : g->location->paths[0]);
                            }
                            else if (index == 1)
                            {
                                (void)shortcut; (void)recipeKnows;
                                m_pendingLaunch = gss::carryover::LaunchConfig{};
                                m_pendingLaunch.exe = "switch:" + title.id;
                                which_game(c, title.name);
                            }
                        }));
                }

                // ---- a homebrew program file on the SD card ----
                void open_program_file(Ctx &ctx)
                {
                    std::string start = ctx.model.plat.browse_root;
                    for (const std::string &root : ctx.model.plat.save_search_roots) { if (ctx.model.plat.files && ctx.model.plat.files->exists(root)) { start = root; break; } }
                    ctx.nav.push(make_file_picker("Choose the program", start, {"nro"}, [this](Ctx &c, const std::string &file)
                    {
                        m_pendingLaunch = gss::carryover::LaunchConfig{};
                        m_pendingLaunch.exe = file;
                        which_game(c, name_from_file(file));
                    }));
                }

                // ---- a game file played in an emulator ----
                void open_rom(Ctx &ctx)
                {
                    const std::vector<std::string> names{"RetroArch", "Another emulator"};
                    ctx.nav.push(make_choice_list("Which emulator?", "The program that plays the game file. Its saves are kept as that emulator's saves, shared with the same emulator on your other devices.", names, 0,
                        [this](Ctx &c, int index)
                        {
                            if (index == 0) { rom_file(c, "RetroArch"); return; }
                            c.nav.push(make_text_input("What is the emulator called?", "", 40, [this](Ctx &c2, const std::string &name) { if (!name.empty()) { rom_file(c2, name); } }));
                        }));
                }

                // What the game is called: asked, unless the library game being set up says it.
                void ask_name(Ctx &ctx, const std::string &suggestion, std::function<void(Ctx &, const std::string &)> named)
                {
                    if (m_known) { named(ctx, m_known->name); return; }
                    ctx.nav.push(make_text_input("What is this game called?", suggestion, 40, std::move(named)));
                }

                void rom_file(Ctx &ctx, const std::string &emulator)
                {
                    std::string start = ctx.model.last_folder().empty() ? ctx.model.plat.browse_root : ctx.model.last_folder();
                    for (const char *guess : {"sdmc:/roms", "sdmc:/ROMs", "sdmc:/retroarch/roms"}) { if (ctx.model.last_folder().empty() && ctx.model.plat.files && ctx.model.plat.files->exists(guess)) { start = guess; break; } }
                    ctx.nav.push(make_file_picker("Choose the game file", start, {}, [this, emulator](Ctx &c, const std::string &rom)
                    {
                        ask_name(c, name_from_file(rom), [this, emulator, rom](Ctx &c2, const std::string &name)
                        {
                            if (name.empty()) { return; }
                            rom_program(c2, emulator, rom, name);
                        });
                    }));
                }

                // The emulator's own program: found where RetroArch usually is, else chosen.
                void rom_program(Ctx &ctx, const std::string &emulator, const std::string &rom, const std::string &name)
                {
                    std::string found;
                    if (emulator == "RetroArch")
                    {
                        for (const char *guess : {"sdmc:/retroarch/retroarch.nro", "sdmc:/switch/retroarch/retroarch.nro", "sdmc:/switch/retroarch.nro", "sdmc:/retroarch.nro"})
                        {
                            if (ctx.model.plat.files && ctx.model.plat.files->exists(guess)) { found = guess; break; }
                        }
                    }
                    if (!found.empty()) { rom_make(ctx, emulator, rom, name, found); return; }
                    std::string start = ctx.model.plat.browse_root;
                    for (const std::string &root : ctx.model.plat.save_search_roots) { if (ctx.model.plat.files && ctx.model.plat.files->exists(root)) { start = root; break; } }
                    ctx.nav.push(make_file_picker("Choose " + emulator + "'s program", start, {"nro"}, [this, emulator, rom, name](Ctx &c, const std::string &program) { rom_make(c, emulator, rom, name, program); }));
                }

                void rom_make(Ctx &ctx, const std::string &emulator, const std::string &rom, const std::string &name, const std::string &program, const std::vector<std::string> &savedFolders = {})
                {
                    std::string error;
                    std::vector<std::string> folders = savedFolders;
                    if (folders.empty() && emulator == "RetroArch") { for (const char *guess : {"sdmc:/retroarch/saves", "sdmc:/retroarch/saves/"}) { if (ctx.model.plat.files && ctx.model.plat.files->exists(guess)) { folders.push_back(guess); break; } } }
                    const std::string id = recipe_for_rom(ctx.model, name, rom, emulator, folders, error);
                    if (id.empty()) { ctx.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                    if (m_known) { carryover_link_game(ctx.model, id, m_known->game_id); }
                    gss::carryover::LaunchConfig launch;
                    launch.exe  = program;
                    launch.args = "{rom}";
                    launch.rom  = rom;
                    if (!set_recipe_launch(ctx.model, id, launch, error)) { ctx.nav.push(make_message("Not saved", error, Tone::Warn)); }
                    continue_with_game(ctx, id);
                }

                // ---- a handheld: ports, programs and scripts, and game files ----
                static std::string folder_and_file(const std::string &path)
                {
                    const size_t slash = path.find_last_of('/');
                    if (slash == std::string::npos) { return path; }
                    const size_t before = path.find_last_of('/', slash == 0 ? 0 : slash - 1);
                    return before == std::string::npos || slash == 0 ? path.substr(slash + 1) : path.substr(before + 1);
                }
                static std::string quote_arg(const std::string &text)
                {
                    std::string out = "\"";
                    for (const char c : text) { if (c == '"' || c == '\\') { out += '\\'; } out += c; }
                    return out + "\"";
                }

                // Every launch script in the frontend's ports folders, except the ones already used by an added game and PortMaster's own.
                void open_ports(Ctx &ctx)
                {
                    struct Port { std::string name, script; };
                    std::vector<Port> ports;
                    std::set<std::string> used;
                    for (const GameEntry &g : ctx.model.games) { if (g.added && g.location) { for (const std::string &p : g.location->processes) { used.insert(p); } } }
                    for (const std::string &dir : ctx.model.plat.port_script_dirs)
                    {
                        std::vector<gss::DirEntry> kids;
                        if (!ctx.model.plat.files || !ctx.model.plat.files->exists(dir) || !ctx.model.plat.files->children(dir, kids)) { continue; }
                        for (const gss::DirEntry &k : kids)
                        {
                            if (k.is_dir || k.name.size() < 4 || k.name.compare(k.name.size() - 3, 3, ".sh") != 0) { continue; }
                            std::string lowered = k.name;
                            for (char &c : lowered) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
                            if (lowered.find("portmaster") != std::string::npos || lowered.find("gamesavesync") != std::string::npos) { continue; }   // the frontend's own entry, and this app's
                            const std::string script = dir.back() == '/' ? dir + k.name : dir + "/" + k.name;
                            if (used.count("cmdline:" + folder_and_file(script))) { continue; }
                            ports.push_back({name_from_file(k.name), script});
                        }
                    }
                    std::sort(ports.begin(), ports.end(), [](const Port &a, const Port &b) { return gss::normalize_title(a.name) < gss::normalize_title(b.name); });
                    if (ports.empty()) { ctx.nav.push(make_message("No ports found", "No launch scripts were found in the ports folders of this device, or every one is already added. A program or script can be added by choosing its file.", Tone::Neutral)); return; }
                    std::vector<std::string> names;
                    for (const Port &p : ports) { names.push_back(p.name); }
                    ctx.nav.push(make_choice_list("A port from PortMaster", "Choose the port. How to start it is its launch script; which game it is comes next.", names, -1,
                        [this, ports](Ctx &c, int index)
                        {
                            if (index < 0 || index >= static_cast<int>(ports.size())) { return; }
                            const Port &p = ports[static_cast<size_t>(index)];
                            start_script(c, p.script, p.name, true);
                        }));
                }

                // A script is started by the frontend's own port launcher when it has one, else by itself; the background program knows it is running by its command line.
                void start_script(Ctx &ctx, const std::string &script, const std::string &name, bool viaLauncher)
                {
                    if (viaLauncher) { script_launch(ctx.model, script, m_pendingLaunch, m_pendingProcesses); }
                    else
                    {
                        m_pendingLaunch = gss::carryover::LaunchConfig{};
                        m_pendingLaunch.exe = script;
                        m_pendingProcesses = {"cmdline:" + folder_and_file(script)};
                    }
                    which_game(ctx, name);
                }

                void open_script(Ctx &ctx)
                {
                    std::string start = ctx.model.plat.browse_root;
                    for (const std::string &dir : ctx.model.plat.port_script_dirs) { if (ctx.model.plat.files && ctx.model.plat.files->exists(dir)) { start = dir; break; } }
                    ctx.nav.push(make_file_picker("Choose the program or script", start, {}, [this](Ctx &c, const std::string &file) { start_script(c, file, name_from_file(file), false); }));
                }

                // A game file: its system comes from the folder it is in ("Game Boy Advance (GBA)" -> GBA), which says its launcher and where its saves are.
                static std::string system_tag(const std::string &rom)
                {
                    const size_t slash = rom.find_last_of('/');
                    if (slash == std::string::npos || slash == 0) { return {}; }
                    const size_t before = rom.find_last_of('/', slash - 1);
                    const std::string folder = rom.substr(before == std::string::npos ? 0 : before + 1, slash - (before == std::string::npos ? 0 : before + 1));
                    const size_t open = folder.find_last_of('('), close = folder.find_last_of(')');
                    return open != std::string::npos && close != std::string::npos && close > open + 1 ? folder.substr(open + 1, close - open - 1) : std::string();
                }

                void open_rom_here(Ctx &ctx)
                {
                    std::string start = ctx.model.last_folder().empty() ? ctx.model.plat.browse_root : ctx.model.last_folder();
                    if (ctx.model.last_folder().empty()) { for (const char *guess : {"/mnt/SDCARD/Roms", "/userdata/roms", "/roms"}) { if (ctx.model.plat.files && ctx.model.plat.files->exists(guess)) { start = guess; break; } } }
                    ctx.nav.push(make_file_picker("Choose the game file", start, {}, [this](Ctx &c, const std::string &rom)
                    {
                        const std::string tag = system_tag(rom);
                        std::string launcher;
                        if (!tag.empty())
                        {
                            for (const std::string &dir : c.model.plat.emulator_launcher_dirs)
                            {
                                const std::string candidate = dir + "/" + tag + ".pak/launch.sh";
                                if (c.model.plat.files && c.model.plat.files->exists(candidate)) { launcher = candidate; break; }
                            }
                        }
                        if (!launcher.empty() && !c.model.plat.rom_saves_dir.empty())
                        {
                            const std::string emulator = c.model.plat.emulator_prefix.empty() ? tag : c.model.plat.emulator_prefix + " " + tag;
                            const std::string folder   = c.model.plat.rom_saves_dir + "/" + tag;
                            ask_name(c, name_from_file(rom), [this, emulator, rom, launcher, folder](Ctx &c2, const std::string &name)
                            {
                                if (!name.empty()) { rom_make(c2, emulator, rom, name, launcher, {folder}); }
                            });
                            return;
                        }
                        // Not a system this frontend knows by its folder: ask which emulator and which program, as on a console.
                        c.nav.push(make_text_input("What is the emulator called?", "", 40, [this, rom](Ctx &c2, const std::string &emulator)
                        {
                            if (emulator.empty()) { return; }
                            ask_name(c2, name_from_file(rom), [this, emulator, rom](Ctx &c3, const std::string &name)
                            {
                                if (!name.empty()) { rom_program(c3, emulator, rom, name); }
                            });
                        }));
                    }));
                }

                // ---- which game is it? (the program or shortcut is chosen; this names the game, so its save is the same one other devices have) ----
                void continue_with_game(Ctx &ctx, const std::string &recipeId) { ctx.nav.push(make_add_game_for(recipeId)); }

                // The game is named. How it starts here (chosen first) is kept for this device, then the screen asks where its saves are.
                void after_named(Ctx &ctx, const std::string &recipeId)
                {
                    if (!m_pendingLaunch.empty())
                    {
                        std::string error;
                        if (!set_recipe_launch(ctx.model, recipeId, m_pendingLaunch, m_pendingProcesses, error)) { ctx.nav.push(make_message("Not saved", error, Tone::Warn)); }
                        m_pendingLaunch = gss::carryover::LaunchConfig{};
                        m_pendingProcesses.clear();
                    }
                    continue_with_game(ctx, recipeId);
                }

                struct HomebrewOption { enum Kind { Recipe, Library, Search, Name, Given } kind; std::string id; int lib{-1}; };
                void which_game(Ctx &ctx, const std::string &givenName)
                {
                    if (m_known)
                    {
                        std::string problem;
                        const std::string id = carryover_recipe_for(ctx.model, *m_known, problem);
                        if (id.empty()) { ctx.nav.push(make_message("That did not work", problem, Tone::Bad)); return; }
                        after_named(ctx, id);
                        return;
                    }
                    std::vector<std::string> names;
                    std::vector<HomebrewOption> options;
                    // A game with the same name as the program comes first: from the shared library, then a recipe here.
                    const std::string wanted = gss::normalize_title(givenName);
                    for (size_t i = 0; i < m_choices.size() && !wanted.empty(); ++i)
                    {
                        if (!m_choices[i].emulator_id.empty() || gss::normalize_title(m_choices[i].name) != wanted) { continue; }
                        names.push_back(m_choices[i].name + "  -  from your shared library");
                        options.push_back({HomebrewOption::Library, "", static_cast<int>(i)});
                    }
                    for (const GameEntry &g : ctx.model.games)
                    {
                        if (g.added || !g.location || !g.supported || wanted.empty() || gss::normalize_title(g.recipe.name) != wanted || covered_by_library(g)) { continue; }
                        if (std::any_of(g.location->paths.begin(), g.location->paths.end(), [](const std::string &p) { return p.compare(0, 7, "nxsave:") == 0; })) { continue; }
                        names.push_back(g.recipe.name + "  -  known here");
                        options.push_back({HomebrewOption::Recipe, g.recipe.id, -1});
                    }
                    if (!givenName.empty())
                    {
                        names.push_back("Name it \"" + givenName + "\"");
                        options.push_back({HomebrewOption::Given, givenName, -1});
                    }
                    // the other games of the shared library (the PC's, not set up here), then our recipes for programs that keep their saves on the SD card
                    for (size_t i = 0; i < m_choices.size(); ++i)
                    {
                        if (!m_choices[i].emulator_id.empty() || gss::normalize_title(m_choices[i].name) == wanted) { continue; }
                        names.push_back(m_choices[i].name + "  -  set up on " + (m_choices[i].where.compare(0, 10, "Set up on ") == 0 ? m_choices[i].where.substr(10) : std::string("no device yet")));
                        options.push_back({HomebrewOption::Library, "", static_cast<int>(i)});
                    }
                    for (const GameEntry &g : ctx.model.games)
                    {
                        if (g.added || !g.location || !g.supported || covered_by_library(g) || (!wanted.empty() && gss::normalize_title(g.recipe.name) == wanted)) { continue; }
                        if (std::any_of(g.location->paths.begin(), g.location->paths.end(), [](const std::string &p) { return p.compare(0, 7, "nxsave:") == 0; })) { continue; }   // a game's own save data
                        names.push_back(g.recipe.name);
                        options.push_back({HomebrewOption::Recipe, g.recipe.id, -1});
                    }
                    if (!ctx.model.gamedb_root().empty()) { names.push_back("Search all games by name..."); options.push_back({HomebrewOption::Search, "", -1}); }
                    names.push_back("Another name: I will type it");
                    options.push_back({HomebrewOption::Name, "", -1});
                    const std::vector<LibraryChoice> library = m_choices;
                    ctx.nav.push(make_choice_list("Which game is it?", "Choose the game this is. Its save is the same one other devices have for it.", names, 0,
                        [this, options, library](Ctx &c, int index)
                        {
                            if (index < 0 || index >= static_cast<int>(options.size())) { return; }
                            const HomebrewOption &o = options[static_cast<size_t>(index)];
                            std::string error;
                            if (o.kind == HomebrewOption::Recipe) { after_named(c, o.id); }
                            else if (o.kind == HomebrewOption::Given)
                            {
                                const std::string id = recipe_for_name(c.model, o.id, error);
                                if (id.empty()) { c.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                                after_named(c, id);
                            }
                            else if (o.kind == HomebrewOption::Library)
                            {
                                const std::string id = carryover_recipe_for(c.model, library[static_cast<size_t>(o.lib)], error);
                                if (id.empty()) { c.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                                after_named(c, id);
                            }
                            else if (o.kind == HomebrewOption::Search) { search_games_then(c); }
                            else
                            {
                                c.nav.push(make_text_input("What is it called?", "", 40, [this](Ctx &c2, const std::string &name)
                                {
                                    if (name.empty()) { return; }
                                    std::string err;
                                    const std::string id = recipe_for_name(c2.model, name, err);
                                    if (id.empty()) { c2.nav.push(make_message("That did not work", err, Tone::Bad)); return; }
                                    after_named(c2, id);
                                }));
                            }
                        }));
                }

                // The database search, ending in the folder step.
                void search_games_then(Ctx &ctx)
                {
                    ctx.nav.push(make_text_input("Which game?", "", 40, [this](Ctx &c, const std::string &query)
                    {
                        if (query.empty()) { return; }
                        const gss::GameDb *db = gamedb_for(c.model);
                        if (!db) { c.nav.push(make_message("No game database", "This device has no game database file (games.tsv) in its recipes folder.", Tone::Warn)); return; }
                        const std::vector<const gss::DbGame *> hits = db->search(query, 12);
                        if (hits.empty()) { c.nav.push(make_message("No game found", "Nothing in the database is called \"" + query + "\". Try fewer words, or name the program yourself.", Tone::Warn)); return; }
                        std::vector<std::string> names;
                        std::vector<gss::DbGame> chosen;
                        for (const gss::DbGame *g : hits) { names.push_back(g->name + (g->steam_id.empty() ? "" : "  (Steam " + g->steam_id + ")")); chosen.push_back(*g); }
                        c.nav.push(make_choice_list("Games matching \"" + query + "\"", "Choose the game. Its save folder is looked for on this device next.", names, -1,
                            [this, chosen](Ctx &cc, int index)
                            {
                                if (index < 0 || index >= static_cast<int>(chosen.size())) { return; }
                                std::string error;
                                const std::string id = recipe_from_db(cc.model, chosen[static_cast<size_t>(index)], error);
                                if (id.empty()) { cc.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                                after_named(cc, id);
                            }));
                    }));
                }

                // A recipe that a library row already covers (same Steam id or name) is not listed twice.
                bool covered_by_library(const GameEntry &g) const
                {
                    for (const LibraryChoice &c : m_choices)
                    {
                        if ((!c.store_app_id.empty() && g.recipe.store_app_id == c.store_app_id) || gss::normalize_title(g.recipe.name) == gss::normalize_title(c.name)) { return true; }
                    }
                    return false;
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32), rowH = f.m.u(86), gap = f.m.u(12);
                    if (m_state == State::Pick)
                    {
                        const auto rows = pick_rows(ctx);
                        m_focus = std::max(0, std::min(m_focus, static_cast<int>(rows.size()) - 1));
                        scroll_to(m_focus, rowH + gap, content.h - f.m.u(20));
                        c.push_clip(content);
                        for (size_t i = 0; i < rows.size(); ++i)
                        {
                            const Rect r{pad, content.y + f.m.u(16) + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                            if (r.bottom() < content.y || r.y > content.bottom()) { continue; }
                            draw_card(f, r, static_cast<int>(i) == m_focus);
                            f.hit(r, static_cast<int>(i));
                            draw_icon(f, rows[i].other ? Icon::Folder : rows[i].search ? Icon::Arrow : rows[i].lib >= 0 ? Icon::Cloud : rows[i].problem ? Icon::Warning : Icon::Device, r.x + f.m.u(50), r.y + rowH / 2, f.m.u(44), rows[i].other ? f.theme.accent : rows[i].lib >= 0 ? f.theme.accent : f.theme.text_dim);
                            if (rows[i].loading) { draw_spinner(f, r.right() - f.m.u(44), r.y + rowH / 2, f.m.u(30)); }
                            c.text(r.x + f.m.u(100), r.y + f.m.u(14), c.fit(rows[i].name, f.m.large(), r.w - f.m.u(130)), f.m.large(), f.theme.text);
                            c.text(r.x + f.m.u(100), r.y + f.m.u(14) + c.line_height(f.m.large()) + f.m.u(4), c.fit(rows[i].sub, f.m.small(), r.w - f.m.u(130)), f.m.small(), f.theme.text_dim);
                        }
                        c.pop_clip();
                        draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(16), f.m.u(8), content.h - f.m.u(32)}, static_cast<int>(rows.size()) * (rowH + gap), content.h - f.m.u(20), m_scroll);
                        return;
                    }

                    // place: where are this game's saves on this device?
                    const GameEntry *game = ctx.model.find(m_gameId);
                    if (!game || !game->location) { return; }
                    const Rect info{pad, content.y + f.m.u(16), content.w - pad * 2, f.m.u(110)};
                    draw_card(f, info, false);
                    draw_icon(f, Icon::Cloud, info.x + f.m.u(48), info.y + info.h / 2, f.m.u(46), m_info_done ? f.theme.accent : f.theme.text_dim);
                    take_info();
                    if (!m_info_done) { draw_spinner(f, info.right() - f.m.u(44), info.y + info.h / 2, f.m.u(34)); }
                    {
                        const std::string line = m_info_done ? m_info_text : "Checking whether Drive already has this game...";
                        const int textW = info.w - f.m.u(170);
                        const int lines = std::min(3, static_cast<int>(c.wrap(line, f.m.body(), textW).size()));
                        const int textH = lines * (c.line_height(f.m.body()) + f.m.u(4));
                        c.text_wrapped({info.x + f.m.u(100), info.y + (info.h - textH) / 2, textW, textH + f.m.u(8)}, line, f.m.body(), f.theme.text, 3);
                    }

                    c.text(pad, info.bottom() + f.m.u(18), "Where are this game's saves on this device?", f.m.large(), f.theme.text);
                    int top = info.bottom() + f.m.u(18) + c.line_height(f.m.large()) + f.m.u(14);
                    // The folder is usually called the same everywhere, so where the other devices keep it is the best clue there is.
                    if (!m_others.empty()) { top = draw_elsewhere(f, m_others, pad, top - f.m.u(8), content.w - pad * 2, size_class(c) == Size::Small ? 2 : 3) + f.m.u(10); }
                    const int rowH2 = f.m.u(70);
                    const std::vector<Choice> options = choices(ctx, *game);
                    const int count = static_cast<int>(options.size()) + 1;
                    m_focus = std::max(0, std::min(m_focus, count - 1));
                    const int stride = rowH2 + f.m.u(10);
                    const Rect view{content.x, top, content.w, std::max(stride, content.bottom() - top)};
                    scroll_to(m_focus, stride, view.h - f.m.u(10));
                    c.push_clip(view);
                    for (int i = 0; i < count; ++i)
                    {
                        const Rect r{pad, top + i * stride - m_scroll, content.w - pad * 2 - f.m.u(16), rowH2};
                        if (r.bottom() < view.y || r.y > view.bottom()) { continue; }
                        draw_card(f, r, i == m_focus);
                        f.hit(r, i);
                        if (i < count - 1)
                        {
                            const std::string &path = options[static_cast<size_t>(i)].path;
                            const bool exists = ctx.model.plat.files->exists(path);
                            draw_icon(f, Icon::Folder, r.x + f.m.u(40), r.y + rowH2 / 2, f.m.u(36), exists ? f.theme.good : f.theme.text_dim);
                            draw_badge(f, r.right() - f.m.u(22), r.y + rowH2 / 2, exists ? "Folder exists" : "Not found", exists ? Tone::Good : Tone::Neutral);
                            const std::string same = same_folder_as(m_others, path);
                            std::string below = same.empty() ? options[static_cast<size_t>(i)].label : "Same folder name as on " + same;
                            if (const auto n = m_counts.find(path); (!m_others.empty() || m_known_places.count(path)) && exists && n != m_counts.end()) { below = (n->second == 0 ? std::string("No save files yet") : std::to_string(n->second) + (n->second == 1 ? " save file" : " save files")) + (below.empty() ? "" : "  -  " + below); }
                            const bool labelled = !below.empty();
                            const int textTop = r.y + (rowH2 - c.line_height(f.m.body()) - (labelled ? c.line_height(f.m.small()) + f.m.u(2) : 0)) / 2;
                            c.text(r.x + f.m.u(84), textTop, fit_end(c, path, f.m.body(), r.w - f.m.u(250)), f.m.body(), f.theme.text);
                            if (labelled) { c.text(r.x + f.m.u(84), textTop + c.line_height(f.m.body()) + f.m.u(2), c.fit(below, f.m.small(), r.w - f.m.u(250)), f.m.small(), same.empty() ? f.theme.text_dim : f.theme.good); }
                        }
                        else
                        {
                            draw_icon(f, Icon::Arrow, r.x + f.m.u(40), r.y + rowH2 / 2, f.m.u(32), f.theme.accent);
                            c.text(r.x + f.m.u(84), r.y + (rowH2 - c.line_height(f.m.bold())) / 2, "Choose another folder...", f.m.bold(), f.theme.accent);
                        }
                    }
                    c.pop_clip();
                    draw_scrollbar(f, {content.right() - f.m.u(20), top, f.m.u(8), view.h}, count * stride, view.h - f.m.u(10), m_scroll);
                }

                // What the background look found (Drive's note, the other devices' folders, matching folders here): taken before drawing and before any key, so the list the
                // player acts on is the one they see.
                void take_info()
                {
                    if (m_state != State::Place || !m_info) { return; }
                    std::lock_guard<std::mutex> lock(m_info->mutex);
                    if (m_info->finished) { m_info_text = m_info->text; m_others = m_info->others; m_found = m_info->found; m_counts = m_info->counts; m_known_places = m_info->known; m_info_done = true; }
                }

                void key(Ctx &ctx, Key k) override
                {
                    take_info();
                    const int n = m_state == State::Pick ? static_cast<int>(pick_rows(ctx).size()) : item_count(ctx);
                    if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Down) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::Accept) { activate(ctx, m_focus); }
                    else if (k == Key::Back)
                    {
                        if (m_state == State::Place && !m_direct) { m_state = State::Pick; m_focus = 0; } else { ctx.nav.pop(); }
                    }
                }
                void hit(Ctx &ctx, int id) override { take_info(); m_focus = id; activate(ctx, id); }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

            private:
                enum class State { Pick, Place };

                // Every place this game can be on this device (all the recipe's locations for this platform), not only the default one.
                struct Choice { std::string location, path, label; };
                std::vector<Choice> choices(const Ctx &ctx, const GameEntry &g) const
                {
                    std::vector<Choice> out;
                    for (const gss::Location *location : g.recipe.for_platform(ctx.model.plat.id))
                    {
                        if (location->kind != "folder") { continue; }
                        const std::string tested = location->status == "verified" ? "tested" : location->status == "partial" ? "partly tested" : location->status == "guess" ? "path is a guess" : "not tested yet";
                        for (const std::string &path : location->paths) { out.push_back({location->id, path, location->app + "  -  " + tested}); }
                    }
                    if (out.empty() && g.location) { for (const std::string &path : g.location->paths) { out.push_back({g.location->id, path, g.location->app}); } }
                    if (g.location)
                    {
                        for (const std::string &path : m_found)
                        {
                            if (std::none_of(out.begin(), out.end(), [&](const Choice &c) { return c.path == path; })) { out.push_back({g.location->id, path, m_known_places.count(path) ? "known save location" : "found on this device"}); }
                        }
                    }
                    // A folder called as on the other devices, with save files in it, is the likeliest; then one of that name; then the rest as they were. Only an order: the
                    // player chooses (as with Carryover's suggestions).
                    auto likely = [&](const Choice &c) { const auto n = m_counts.find(c.path); return same_folder_as(m_others, c.path).empty() ? 0 : n != m_counts.end() && n->second > 0 ? 2 : 1; };
                    if (!m_others.empty()) { std::stable_sort(out.begin(), out.end(), [&](const Choice &a, const Choice &b) { return likely(a) > likely(b); }); }
                    // Of the known places the one that holds saves comes first.
                    if (!m_known_places.empty()) { std::stable_partition(out.begin(), out.end(), [&](const Choice &c) { const auto n = m_counts.find(c.path); return n != m_counts.end() && n->second > 0; }); }
                    // Places that exist on this device come first. If any exist, the ones that do not are left out (they are other systems'
                    // paths, such as a Steam Deck's); if none exist, show only the first few so the way to choose a folder stays in reach.
                    std::stable_partition(out.begin(), out.end(), [&](const Choice &c) { return ctx.model.plat.files->exists(c.path); });
                    size_t found = 0;
                    while (found < out.size() && ctx.model.plat.files->exists(out[found].path)) { ++found; }
                    out.resize(found > 0 ? found : std::min<size_t>(out.size(), 3));
                    return out;
                }

                int item_count(Ctx &ctx) const
                {
                    const GameEntry *g = ctx.model.find(m_gameId);
                    return g ? static_cast<int>(choices(ctx, *g).size()) + 1 : 1;
                }

                void scroll_to(int index, int stride, int viewH)
                {
                    const int top = index * stride;
                    if (top < m_scroll) { m_scroll = top; }
                    if (top + stride > m_scroll + viewH) { m_scroll = top + stride - viewH; }
                    m_scroll = std::max(0, m_scroll);
                }

                void activate(Ctx &ctx, int index)
                {
                    if (m_state == State::Pick)
                    {
                        const auto rows = pick_rows(ctx);
                        if (index < 0 || index >= static_cast<int>(rows.size())) { return; }
                        if (rows[static_cast<size_t>(index)].other) { add_other(ctx); return; }
                        if (rows[static_cast<size_t>(index)].search) { search_games(ctx); return; }
                        if (rows[static_cast<size_t>(index)].titles) { list_installed_titles(ctx); return; }
                        if (rows[static_cast<size_t>(index)].homebrew) { open_program_file(ctx); return; }
                        if (rows[static_cast<size_t>(index)].rom) { open_rom(ctx); return; }
                        if (rows[static_cast<size_t>(index)].door == 1) { open_ports(ctx); return; }
                        if (rows[static_cast<size_t>(index)].door == 2) { open_script(ctx); return; }
                        if (rows[static_cast<size_t>(index)].door == 3) { open_rom_here(ctx); return; }
                        if (rows[static_cast<size_t>(index)].door == 4) { which_game(ctx, m_known->name); return; }
                        if (rows[static_cast<size_t>(index)].loading) { return; }
                        if (rows[static_cast<size_t>(index)].problem) { m_libStarted = false; m_libError.clear(); m_choices.clear(); return; }   // try the library again
                        std::string pickedId = rows[static_cast<size_t>(index)].id;
                        if (rows[static_cast<size_t>(index)].lib >= 0)
                        {
                            // From the shared library: the recipe is found or made, and the first sync will join exactly this game.
                            std::string error;
                            pickedId = carryover_recipe_for(ctx.model, m_choices[static_cast<size_t>(rows[static_cast<size_t>(index)].lib)], error);
                            if (pickedId.empty()) { ctx.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                        }
                        const GameEntry *g = ctx.model.find(pickedId);
                        if (!g || !g->supported)
                        {
                            ctx.nav.push(make_message("Not supported yet", "This game's saves are not in an ordinary folder on this device, so it cannot be synced here yet.", Tone::Warn));
                            return;
                        }
                        m_gameId   = g->recipe.id;
                        m_gameName = g->recipe.name;
                        m_state    = State::Place;
                        m_focus    = 0;
                        m_info_done = false;
                        m_info_text.clear();
                        m_others.clear();
                        m_found.clear();
                        m_counts.clear();
                        m_known_places.clear();
                        m_info = std::make_shared<InfoShared>();
                        m_pendingStart = true;
                        return;
                    }
                    const GameEntry *g = ctx.model.find(m_gameId);
                    if (!g || !g->location) { return; }
                    const std::vector<Choice> options = choices(ctx, *g);
                    const int last = static_cast<int>(options.size());
                    if (index < last)
                    {
                        confirm_add(ctx, m_gameId, options[static_cast<size_t>(index)].location, options[static_cast<size_t>(index)].path);
                    }
                    else
                    {
                        const std::string id = m_gameId, loc = g->location->id;
                        const std::string start = picker_start(ctx.model);
                        ctx.nav.push(make_folder_picker("Choose the save folder for " + m_gameName, start, [id, loc](Ctx &c, const std::string &folder) { confirm_add(c, id, loc, folder); }, m_others));
                    }
                }

                void start_info(Ctx &ctx)
                {
                    Model *model = &ctx.model;
                    auto shared  = m_info;
                    const std::string id = m_gameId;
                    // A copy: the list of games is the screen's, and is made anew when another game is set up while this is still looking.
                    std::shared_ptr<GameEntry> copy;
                    if (const GameEntry *game = ctx.model.find(id))
                    {
                        copy = std::make_shared<GameEntry>(*game);
                        copy->location = game->location ? copy->recipe.find_location(game->location->id) : nullptr;
                    }
                    ctx.worker.start([model, shared, id, copy]()
                    {
                        std::string text, problem;
                        std::vector<std::string> suggested;
                        if (const GameEntry *game = copy.get())
                        {
                            const SuggestResult known = suggest_saves(*model, game->recipe.store_app_id, game->recipe.name);
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            for (const SaveSuggestion &s : known.suggestions)
                            {
                                if (!s.exists) { continue; }
                                suggested.push_back(s.folder);
                                shared->known.insert(s.folder);
                                shared->counts[s.folder] = s.files;
                            }
                            shared->found = suggested;
                        }
                        if (!model->plat.cloud->ready(problem)) { text = problem; }
                        else if (!model->plat.cloud->signed_in()) { text = "Sign in to Drive from the home screen to see whether it already has this game."; }
                        else if (auto cloud = model->open_cloud(problem); cloud && carryover_enabled(*model))
                        {
                            std::vector<gss::carryover::Elsewhere> others;
                            text = copy ? carryover_cloud_note(*model, *cloud, copy->recipe, &others) : std::string();
                            std::vector<std::string> found;
                            std::map<std::string, int> counts;
                            if (const GameEntry *game = copy.get(); game && !others.empty())
                            {
                                found = find_same_folders(*model, *game, others);
                                for (const gss::Location *location : game->recipe.for_platform(model->plat.id))
                                {
                                    for (const std::string &path : location->paths) { if (path.compare(0, 7, "nxsave:") != 0) { counts[path] = save_files_in(*model, path, location->include, location->exclude); } }
                                }
                                if (game->location) { for (const std::string &path : found) { counts[path] = save_files_in(*model, path, game->location->include, game->location->exclude); } }
                            }
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->others = std::move(others);
                            for (const std::string &path : suggested) { if (std::find(found.begin(), found.end(), path) == found.end()) { found.push_back(path); } }
                            shared->found  = std::move(found);
                            for (const auto &[path, count] : counts) { shared->counts[path] = count; }
                        }
                        else if (cloud)
                        {
                            gss::Pointer pointer;
                            const gss::Result r = gss::layout::read_pointer(*cloud, id, pointer);
                            if (r == gss::Result::Ok) { text = "Drive already has this game: the newest save is from " + pointer.device + ", " + format_time(pointer.time) + ", " + std::to_string(pointer.count) + " files. Adding it here links this device to it."; }
                            else if (r == gss::Result::NotFound) { text = "Drive has nothing for this game yet. Adding it here starts it on Drive."; }
                            else { text = "Drive could not be checked right now. You can still add the game."; }
                        }
                        else { text = problem; }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->text = text; shared->finished = true;
                    });
                }

                // Any game by name, from the game database: the recipe is made on the spot and the screen carries on at "where are the saves".
                void search_games(Ctx &ctx)
                {
                    ctx.nav.push(make_text_input("Which game?", "", 40, [](Ctx &c, const std::string &query)
                    {
                        if (query.empty()) { return; }
                        const gss::GameDb *db = gamedb_for(c.model);
                        if (!db) { c.nav.push(make_message("No game database", "This device has no game database file (games.tsv) in its recipes folder.", Tone::Warn)); return; }
                        const std::vector<const gss::DbGame *> hits = db->search(query, 12);
                        if (hits.empty()) { c.nav.push(make_message("No game found", "Nothing in the database is called \"" + query + "\". Try fewer words, or use Other game and choose its save folder yourself.", Tone::Warn)); return; }
                        std::vector<std::string> names;
                        std::vector<gss::DbGame> chosen;
                        for (const gss::DbGame *g : hits) { names.push_back(g->name + (g->steam_id.empty() ? "" : "  (Steam " + g->steam_id + ")")); chosen.push_back(*g); }
                        c.nav.push(make_choice_list("Games matching \"" + query + "\"", "Choose the game. Its save folder is looked for on this device next.", names, -1,
                            [chosen](Ctx &cc, int index)
                            {
                                if (index < 0 || index >= static_cast<int>(chosen.size())) { return; }
                                std::string error;
                                const std::string id = recipe_from_db(cc.model, chosen[static_cast<size_t>(index)], error);
                                if (id.empty()) { cc.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
                                cc.nav.push(make_add_game_for(id));
                            }));
                    }));
                }

                void add_other(Ctx &ctx)
                {
                    const std::string start = picker_start(ctx.model);
                    ctx.nav.push(make_folder_picker("Choose the game's save folder", start, [](Ctx &c, const std::string &folder)
                    {
                        c.nav.push(make_text_input("What is this game called?", last_part(folder), 40, [folder](Ctx &c2, const std::string &name)
                        {
                            if (name.empty()) { return; }
                            std::string id = gss::slug(name);
                            if (id == "device") { id = "game"; }
                            std::string unique = id;
                            for (int n = 2; c2.model.find(unique); ++n) { unique = id + "-" + std::to_string(n); }
                            const std::string location = "custom-" + c2.model.plat.id;
                            gss::Json recipe = gss::Json::object();
                            gss::Json loc = gss::Json::object(), paths = gss::Json::array(), include = gss::Json::array(), locations = gss::Json::array();
                            paths.push(folder);
                            include.push("*");
                            loc.set("id", location).set("platform", c2.model.plat.id).set("app", "Added by hand on " + c2.model.device()).set("paths", paths).set("include", include);
                            locations.push(loc);
                            recipe.set("schema", 1).set("id", unique).set("name", name).set("locations", locations).set("notes", "Made on this device. Every file in the folder is synced.");
                            c2.model.plat.files->write(c2.model.plat.data_dir, "recipes/" + unique + ".json", recipe.dump(true));
                            c2.model.reload_recipes();
                            confirm_add(c2, unique, location, folder);
                        }));
                    }));
                }

                State m_state{State::Pick};
                struct LibShared
                {
                    std::mutex mutex;
                    bool finished{false}, ok{false};
                    std::string error;
                    std::vector<LibraryChoice> rows;
                };
                std::shared_ptr<TitlesShared> m_titles;
                bool m_titlesLoading{false};
                gss::carryover::LaunchConfig m_pendingLaunch;   // how the game being added starts on this device, until it is named
                std::vector<std::string> m_pendingProcesses;    // the program names it runs as (what the background program watches)
                std::shared_ptr<LibraryChoice> m_known;         // the library game being set up, when it was chosen first
                std::shared_ptr<LibShared> m_lib;
                bool m_libStarted{false}, m_libLoading{false};
                std::string m_libError;
                std::vector<LibraryChoice> m_choices;
                int m_focus{0}, m_scroll{0};
                std::string m_gameId, m_gameName{"Add a game"};
                bool m_direct{false}, m_pendingStart{false};
                bool m_info_done{false};
                std::string m_info_text;
                std::vector<gss::carryover::Elsewhere> m_others;
                std::vector<std::string> m_found;
                std::map<std::string, int> m_counts;
                std::set<std::string> m_known_places;
                std::shared_ptr<InfoShared> m_info{std::make_shared<InfoShared>()};
        };
    } // namespace

    void open_save_folder_choice(Ctx &ctx, const std::string &gameId, const std::string &locationId, const std::string &folder) { confirm_add(ctx, gameId, locationId, folder); }

    void set_up_game(Ctx &ctx, const LibraryChoice &choice)
    {
        const std::string wanted = gss::normalize_title(choice.name);
        const bool asks = ctx.model.plat.list_titles || !ctx.model.plat.port_script_dirs.empty();
        const bool known = std::any_of(ctx.model.games.begin(), ctx.model.games.end(), [&](const GameEntry &g)
        {
            // A recipe here that says how the game starts answers the first question.
            return !g.added && g.supported && g.location && !g.location->launch.empty()
                && ((!choice.store_app_id.empty() && g.recipe.store_app_id == choice.store_app_id) || gss::normalize_title(g.recipe.name) == wanted);
        });
        if (asks && !known) { ctx.nav.push(std::make_unique<AddGame>(choice)); return; }
        std::string error;
        const std::string id = carryover_recipe_for(ctx.model, choice, error);
        if (id.empty()) { ctx.nav.push(make_message("That did not work", error, Tone::Bad)); return; }
        ctx.nav.push(make_add_game_for(id));
    }

    std::unique_ptr<Screen> make_add_game() { return std::make_unique<AddGame>(); }
    std::unique_ptr<Screen> make_add_game_for(const std::string &gameId) { return std::make_unique<AddGame>(gameId); }
} // namespace gssui
