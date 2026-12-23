// Shared by the screenshot tool and the UI tests: a rig that drives the real app with fake files and a fake cloud, and the scripted tour
// of every screen.
#pragma once
#include "testimages.hpp"
#include "../src/model.hpp"
#include "gssui/app.hpp"
#include "gss/sync.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../core/testsupport/zlibcodec.hpp"

#include <chrono>
#include <functional>
#include <thread>

namespace gssui_test
{
using namespace gssui;
using gss::MemoryFiles;

    static const char *RECIPES[] = {
        R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
            {"id":"switch-nx","platform":"switch","app":"insaniquarium_nx","paths":["/switch/insaniquarium/userdata"],"include":["*.dat"]},
            {"id":"mac-portable","platform":"test","app":"Insaniquarium Portable","paths":["/Users/crab/Library/Application Support/InsaniquariumPortable/userdata"],"include":["*.dat"]}],
            "summary":{"file":"info.dat","progress":"ms","fields":[{"tag":"tank"},{"label":"level","tag":"level","kind":"number"},{"tag":"ms","kind":"hours"}]}})RCP",
        R"RCP({"schema":1,"id":"stardew-valley","name":"Stardew Valley","locations":[
            {"id":"mac-steam","platform":"test","app":"Stardew Valley (Steam)","paths":["/Users/crab/.config/StardewValley/Saves"],"include":["*/*"],"exclude":["*_old"]}]})RCP",
        R"RCP({"schema":1,"id":"hollow-knight","name":"Hollow Knight","locations":[
            {"id":"hk","platform":"test","app":"Hollow Knight (Steam)","paths":["/Users/crab/Library/Application Support/unity.Team Cherry.Hollow Knight"],"include":["*.dat"]}]})RCP"};

    /// A cloud service for the harness: a folder, with scripted sign-in states.
    class TestService : public CloudService
    {
        public:
            explicit TestService(gss::FileAccess &files) : m_files(files) {}
            bool is_signed{true};
            bool ready_ok{true};
            bool ready(std::string &problem) override { problem = "No Google client file found."; return ready_ok; }
            bool signed_in() override { return is_signed; }
            std::unique_ptr<gss::Cloud> open(std::string &) override { return std::make_unique<gss::FolderCloud>(m_files, "/cloud"); }
            bool begin_sign_in(gss::DeviceCode &code, std::string &) override
            {
                code.user_code = "BJM-PMM-ZSCS"; code.url = "https://www.google.com/device"; code.expires_in = 1800; code.interval = 5;
                return true;
            }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Waiting; }
            void sign_out() override { is_signed = false; }
            std::string name() const override { return "Google Drive"; }

        private:
            gss::FileAccess &m_files;
    };

    struct Rig
    {
        MemoryFiles disk, cloudDisk;
        gss::FakeClock clock;
        gss::ZlibCodec codec;
        TestService service{cloudDisk};
        Platform plat;
        std::unique_ptr<App> app;
        bool running{false};   // the game "is running" (only for a rig made with launch)

        explicit Rig(bool carryover = false, bool gamedb = false, bool launch = false, int extraGames = 0)
        {
            for (int i = 0; i < 3; ++i) { disk.put("/recipes", std::string("r") + std::to_string(i) + ".json", RECIPES[i]); }
            plat.id = "test"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.browse_root = "/Users/crab";
            plat.browse_shortcuts = {"/Users/crab/Documents", "/Users/crab/.config"};
            plat.controller_style = true;
            plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
            // Existing saves on this device, and one device's upload already on Drive.
            disk.put("/Users/crab/Library/Application Support/InsaniquariumPortable/userdata", "users.dat", "Crab");
            disk.put("/Users/crab/Library/Application Support/InsaniquariumPortable/userdata", "user1.dat", "progress");
            disk.put("/Users/crab/Library/Application Support/InsaniquariumPortable/userdata", "info.dat", "<tank>Crab's tank</tank><level>3</level><ms>5400000</ms>");
            disk.put("/Users/crab/.config/StardewValley/Saves", "Espresso_1/Espresso_1", "farm");
            disk.put("/Users/crab/.config/StardewValley/Saves", "Espresso_1/SaveGameInfo", "<Farmer/>");
            disk.put("/Users/crab/Documents", "readme.txt", "x");
            disk.roots.insert("/Users/crab/.config/StardewValley/Saves");
            gss::Json cfg = gss::Json::object(), games = gss::Json::object();
            gss::Json a = gss::Json::object(), b = gss::Json::object();
            a.set("location", "mac-portable").set("root", "/Users/crab/Library/Application Support/InsaniquariumPortable/userdata");
            b.set("location", "mac-steam").set("root", "/Users/crab/.config/StardewValley/Saves");
            // This device can start a game: Insaniquarium has a program to run (kept for this device, as the Add screen does), and "playing" lasts until the test says it is over.
            if (launch)
            {
                gss::Json how = gss::Json::object();
                how.set("exe", "/usr/bin/game");
                a.set("launch", how);
                plat.launch_start = [this](const gss::LaunchSpec &, std::string &) { running = true; return true; };
                plat.launch_running = [this]() { return running; };
                plat.launch_ended = []() {};
            }
            games.set("insaniquarium", a).set("stardew-valley", b);
            // A bigger, more varied library: long names, accents, another script, a tall picture, a wide one and none.
            if (extraGames > 0)
            {
                static const char *NAMES[] = {"Celeste", "Hollow Knight: Silksong Collector's Edition Remastered", "\xC3\x9Cnterwegs im K\xC3\xB6nigreich", "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0", "A", "Super Mario Odyssey",
                                              "The Legend of Zelda: Breath of the Wild", "Dave the Diver", "Hades", "Cuphead", "Disco Elysium", "Stray"};
                for (int i = 0; i < extraGames && i < 12; ++i)
                {
                    const std::string id = "extra-" + std::to_string(i);
                    gss::Json recipe = gss::Json::object(), loc = gss::Json::object(), paths = gss::Json::array(), include = gss::Json::array(), locations = gss::Json::array();
                    include.push("*");
                    loc.set("id", "x").set("platform", "test").set("app", "Test").set("paths", paths).set("include", include);
                    locations.push(loc);
                    recipe.set("schema", 1).set("id", id).set("name", NAMES[i]).set("locations", locations);
                    disk.put("/recipes", id + ".json", recipe.dump(true));
                    disk.put("/g/" + id, "save.dat", "data " + std::to_string(i));
                    gss::Json g = gss::Json::object();
                    g.set("location", "x").set("root", "/g/" + id);
                    games.set(id, g);
                    if (i % 3 == 0) { disk.put("/data", "covers/" + id + ".img", std::string(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len)); }
                    if (i % 3 == 1) { disk.put("/data", "covers/" + id + ".img", std::string(reinterpret_cast<const char *>(kJpg120x56), kJpg120x56_len)); }
                }
            }
            cfg.set("games", games).set("device", "Calebs MacBook").set("keep", 5);
            if (carryover)
            {
                // Saves kept in Carryover's layout; this test platform is not a PC, so the games are put in the PC group outright.
                cfg.set("carryover", true).set("device_id", "device-test");
                disk.put("/data", "carryover.json", R"({"games":{"insaniquarium":{"choice":"pc"},"stardew-valley":{"choice":"pc"}}})");
            }
            disk.put("/data", "config.json", cfg.dump(true));
            if (gamedb)
            {
                disk.put("/recipes", "games.tsv", "# gss-gamedb 1: a small test file\nCeleste\t504230\t<xdgData>/Celeste/Saves/*.celeste\nHollow Knight\t367520\t<xdgConfig>/unity3d/Team Cherry/Hollow Knight/*.dat\n"
                                                  "Stardew Valley\t413150\t<xdgConfig>/StardewValley/Saves\n");
                plat.home_dir = "/Users/crab";
            }
            app = std::make_unique<App>(plat);
        }

        // Upload the Insaniquarium save from "the other device" so there is something on Drive.
        void seed_other_device(bool conflict)
        {
            gss::Recipe recipe; std::string e;
            gss::parse_recipe(RECIPES[0], recipe, e);
            MemoryFiles otherDisk; gss::FakeClock otherClock; gss::FolderCloud cloud(cloudDisk, "/cloud");
            otherDisk.put("/s", "users.dat", "Crab"); otherDisk.put("/s", "user1.dat", conflict ? "other progress" : "progress");
            otherDisk.put("/s", "info.dat", conflict ? "<tank>Crab's tank</tank><level>5</level><ms>10800000</ms>" : "<tank>Crab's tank</tank><level>3</level><ms>5400000</ms>");
            gss::Settings settings; settings.device = "Switch";
            gss::Sync sync(gss::Adapters{&otherDisk, &cloud, nullptr, &otherClock, &codec}, "/other", settings);
            gss::GameTarget target{&recipe, recipe.find_location("switch-nx"), "/s"};
            gss::Plan plan; sync.plan(target, plan, e); sync.execute(target, plan);
        }

        // The same for Stardew Valley, whose recipe here has no progress summary: a conflict then can only be told apart by the change times.
        void seed_other_stardew()
        {
            gss::Recipe recipe; std::string e;
            gss::parse_recipe(RECIPES[1], recipe, e);
            MemoryFiles otherDisk; gss::FakeClock otherClock; gss::FolderCloud cloud(cloudDisk, "/cloud");
            otherClock.time += 3600;      // the other device saved an hour after this one's files
            otherDisk.put("/s", "Espresso_1/Espresso_1", "farm from the other device");
            otherDisk.put("/s", "Espresso_1/SaveGameInfo", "<Farmer/>");
            gss::Settings settings; settings.device = "Switch";
            gss::Sync sync(gss::Adapters{&otherDisk, &cloud, nullptr, &otherClock, &codec}, "/other", settings);
            gss::GameTarget target{&recipe, recipe.find_location("mac-steam"), "/s"};
            gss::Plan plan; sync.plan(target, plan, e); sync.execute(target, plan);
        }

        void settle(int maxMs = 4000)
        {
            for (int i = 0; i < maxMs / 2; ++i)
            {
                app->update(app->busy() ? 0.0f : 0.016f);   // however long the work takes here, a spinner is then in the same place
                if (app->busy()) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
                if (!app->quiet()) { continue; }
                app->update(0.016f);
                // Quiet between two small pieces of work (one cover done, the next not started) is not the end: look on for a while, without letting time pass for
                // whatever moves on the screen.
                int idle = 0;
                while (idle < 40 && app->quiet() && !app->busy()) { app->update(0.0f); ++idle; }
                if (idle == 40) { break; }
            }
        }
        void press(Key k) { app->handle(Event::press(k)); settle(); }
        void presses(std::initializer_list<Key> keys) { for (Key k : keys) { press(k); } }
    };


/// Walks every screen with the controller keys and calls onShot at each interesting state.
inline void walk_screens(const std::function<void(Rig &, const std::string &)> &onShot)
{
        {   // the library, with Drive already holding the same saves from another device; then a game's page
            Rig rig;
            rig.seed_other_device(false);
            rig.settle();
            onShot(rig, "home");
            rig.press(Key::Accept);       // open Insaniquarium: the page starts on Back
            rig.settle();
            onShot(rig, "game");
            rig.presses({Key::Down, Key::Down});   // to "Restore an older save": the page scrolls to it
            onShot(rig, "game-bottom");
            rig.presses({Key::Back, Key::Down, Key::Accept});   // back to the library, down to its button, press it: a sync here
            rig.settle();
            onShot(rig, "home-synced");
        }
        {   // a bigger, more varied library: long names, accents, another script, tall, wide and missing pictures
            Rig rig(false, false, false, 12);
            rig.settle();
            onShot(rig, "library-many");
            rig.presses({Key::Right, Key::Right, Key::Down});
            onShot(rig, "library-many-play");
            for (int i = 0; i < 6; ++i) { rig.press(Key::Down); }
            onShot(rig, "library-many-scrolled");
        }
        {   // a device that can start games: a game with a conflict is flagged, its page says so, and "Resolve" leads to the choice
            Rig rig(false, false, true);
            rig.seed_other_device(true);
            rig.settle();
            onShot(rig, "home-conflict");
            rig.press(Key::Accept);
            rig.settle();
            onShot(rig, "game-conflict");
            rig.presses({Key::Down, Key::Down, Key::Accept});   // the Resolve button under the Saves card
            rig.settle();
            onShot(rig, "conflict");
            rig.press(Key::Down);
            rig.press(Key::Accept);       // use the Drive save
            rig.settle();
            onShot(rig, "sync-result");
        }
        {   // pressing Play: sync, then the game runs
            Rig rig(false, false, true);
            rig.seed_other_device(false);
            rig.settle();
            rig.presses({Key::Down, Key::Accept});   // the cover's Play button
            for (int i = 0; i < 3000 && !rig.running; ++i) { rig.app->update(0.0f); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }   // until the game has started (not a state in between)
            rig.settle();
            onShot(rig, "play-session");
        }
        {   // a conflict with no progress info to compare: the later change time is the only hint
            Rig rig;
            rig.seed_other_stardew();
            rig.settle();
            rig.presses({Key::Right, Key::Down, Key::Accept});   // Stardew Valley is the second game: its button
            rig.settle();
            onShot(rig, "conflict-by-time");
        }
        {   // a game kept in Carryover's layout: what its page says, and the choice of where its saves go
            Rig rig(true);
            rig.seed_other_device(false);
            rig.settle();
            rig.press(Key::Accept);       // open Insaniquarium
            rig.settle();
            onShot(rig, "game-carryover");
            rig.presses({Key::Down, Key::Right, Key::Right, Key::Accept});   // the buttons: Sync now, Edit, More
            onShot(rig, "game-more");
            rig.press(Key::Accept);       // "Where its saves go"
            onShot(rig, "carryover-group");
        }
        {   // the add-a-game list when a game database is present: any game by name
            Rig rig(false, true);
            rig.seed_other_device(false);
            rig.settle();
            rig.presses({Key::Up, Key::Right, Key::Accept});    // the library's Add game button
            onShot(rig, "add-pick-search");
        }
        {   // the sections, add game, folder picker, keyboard
            Rig rig;
            rig.seed_other_device(false);
            rig.settle();
            rig.press(Key::PageDown);     // Cloud
            onShot(rig, "cloud");
            rig.press(Key::PageDown);     // Settings
            onShot(rig, "settings");
            rig.presses({Key::Down, Key::Accept});   // device name -> keyboard
            onShot(rig, "keyboard");
            rig.press(Key::Back);
            rig.press(Key::Back);
            rig.press(Key::Back);         // back to the library
            rig.presses({Key::Up, Key::Right, Key::Accept});
            onShot(rig, "add-pick");
            rig.press(Key::Accept);       // Hollow Knight
            rig.settle();
            onShot(rig, "add-place");
            rig.press(Key::Down);
            rig.press(Key::Accept);       // choose another folder
            onShot(rig, "folder-picker");
        }
        {   // versions
            Rig rig;
            rig.seed_other_device(true);
            rig.settle();
            rig.press(Key::Accept);
            rig.settle();
            rig.presses({Key::Down, Key::Down, Key::Accept});    // "Restore an older save"
            rig.settle();
            onShot(rig, "versions");
        }
        {   // not signed in
            Rig rig;
            rig.service.is_signed = false;
            rig.settle();
            onShot(rig, "signin-banner");
            rig.presses({Key::Up, Key::Accept});   // the Sign in button
            rig.settle();
            onShot(rig, "signin-code");
        }
        {   // the backups of a game in Carryover's layout: one on Drive, and a copy kept on this device, which has no pin
            Rig rig(true);
            rig.settle();
            rig.press(Key::Accept);
            rig.settle();
            rig.presses({Key::Down, Key::Down, Key::Accept});    // "Restore an older save": opening it gives the game its folder on Drive
            rig.settle();
            std::string text;
            rig.cloudDisk.read("/cloud", "library.json", text);
            gss::Json library;
            gss::Json::parse(text, library);
            if (!library.get("games").items().empty())
            {
                const std::string id = library.get("games").items()[0].get("id").str();
                rig.cloudDisk.put("/cloud", "games/" + id + "/backups/20261202T101500.000Z_Handheld_local.zip", "x");
                rig.disk.put("/data", "carryover/safety/" + id + "/20261201T101500.000Z_Handheld_safety.zip", "x");
            }
            rig.press(Key::Back);
            rig.press(Key::Accept);       // the cursor is still on "Restore an older save"
            rig.settle();
            onShot(rig, "backups-carryover");
            rig.presses({Key::Down, Key::Accept});
            onShot(rig, "backups-device-copy");
        }
        {   // the shared library's games that are not set up here
            Rig rig(true);
            rig.cloudDisk.put("/cloud", "library.json", R"LIB({"version":2,"games":[
              {"id":"c1","name":"Celeste","storeAppId":"504230","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/c"}}}},
              {"id":"z1","name":"Zelda: Link's Awakening","slots":[{"key":"saves","label":"Saves"}],"emulators":[{"emulatorId":"retroarch","slots":[{"key":"saves","label":"Saves"}]}],
               "devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/z"},"emulators":{"retroarch":{"paths":{"saves":"/r"}}}}}}],
              "emulators":[{"id":"retroarch","name":"RetroArch","preset":"retroarch","devices":{}}],"devices":{"pc-1":{"name":"Desktop","platform":"linux"}}})LIB");
            rig.settle(); rig.settle();
            onShot(rig, "library-needs-setup");
            rig.press(Key::Left); rig.press(Key::Accept);   // the cursor stayed on the game it was on; Celeste came in before it
            onShot(rig, "shared-game-page");
            rig.press(Key::Accept);
            rig.settle();
            onShot(rig, "shared-game-place");
        }
        {   // the known save locations of a game, from its Edit page
            Rig rig(true, true);
            rig.settle(); rig.settle();
            rig.presses({Key::Right, Key::Accept});
            rig.settle();
            rig.presses({Key::Down, Key::Right, Key::Accept});             // Edit
            rig.presses({Key::Down, Key::Down, Key::Down});
            onShot(rig, "edit-suggest");
            rig.press(Key::Accept);
            rig.settle();
            onShot(rig, "suggestions");
            rig.press(Key::Accept);
            onShot(rig, "suggestion-use");
        }
        {   // choosing a cover: the choices without and with a key, and SteamGridDB's covers
            struct GridHttp : gss::Http
            {
                gss::HttpResponse perform(const gss::HttpRequest &request) override
                {
                    gss::HttpResponse out;
                    out.status = 200;
                    if (request.url.find("/api/v2/") != std::string::npos)
                    {
                        std::string list;
                        for (int i = 1; i <= 14; ++i) { list += std::string(i > 1 ? "," : "") + "{\"id\":" + std::to_string(i) + ",\"url\":\"https://cdn2.steamgriddb.com/grid/" + std::to_string(i) + ".png\"}"; }
                        out.body = request.url.find("/search/") != std::string::npos ? R"({"success":true,"data":[{"id":9,"name":"Insaniquarium! Deluxe","release_date":1094774400}]})" : "{\"success\":true,\"data\":[" + list + "]}";
                    }
                    else if (request.url.find("cdn2.steamgriddb.com") != std::string::npos && request.url.find("/3.png") == std::string::npos) { out.body.assign(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len); }
                    else { out.status = 404; }
                    return out;
                }
            } http;
            Rig rig(true);
            rig.app->model().plat.http = &http;
            rig.settle();
            rig.press(Key::Accept);
            rig.settle();
            rig.presses({Key::Down, Key::Right, Key::Accept});             // Edit
            if (rig.app->screen_title().compare(0, 4, "Edit") != 0) { rig.presses({Key::Back, Key::Right, Key::Accept}); }
            rig.presses({Key::Down, Key::Down});
            onShot(rig, "edit-cover");
            rig.press(Key::Accept);
            onShot(rig, "cover-choices");
            rig.presses({Key::Down, Key::Accept});
            onShot(rig, "grid-key");
            rig.press(Key::Back);
            rig.app->model().config.set("steamgriddb_key", "good");
            rig.presses({Key::Accept, Key::Down, Key::Accept});
            rig.settle();
            if (rig.app->screen_depth() > 0 && rig.app->model().find("insaniquarium")->recipe.store_app_id.empty()) { rig.press(Key::Accept); rig.settle(); }
            rig.press(Key::Right);
            onShot(rig, "cover-picker");
            rig.app->model().plat.http = nullptr;
        }
}
} // namespace gssui_test
