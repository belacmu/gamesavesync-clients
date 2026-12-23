// Playing a game from the app (ui/src/play.cpp and the Play flow in screens_sync.cpp), with a fake game that a test starts and ends:
//  - the sync before playing (upload / download / conflict), the lock, the launch, the wait, the upload and the release at the end;
//  - the scheduler leaving a game in a play session alone, and a session nobody looks after any more being finished by the next program that runs;
//  - a game that cannot be started, another device's lock, a cloud that is down when the game ends.
// Two or three devices share one cloud folder, as in life. Time is simulated.
#include "screenshot.hpp"
#include "gssui/app.hpp"
#include "../src/carryover_ui.hpp"
#include "../src/shared_games.hpp"
#include "../src/steam_search.hpp"
#include "../src/grid_art.hpp"
#include "../src/covers.hpp"
#include "../src/chrome.hpp"
#include "../src/gamedb_ui.hpp"
#include "../src/covers.hpp"
#include "testimages.hpp"
#include "../src/model.hpp"
#include "../src/play.hpp"
#include "../src/titles_ui.hpp"
#include "gss/carryover.hpp"
#include "gss/sync.hpp"
#include "../../core/testsupport/cloudsave.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../core/testsupport/zlibcodec.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <thread>

using namespace gssui;
using gss::MemoryFiles;

namespace
{
    int g_checks = 0, g_failures = 0;
    void check(bool ok, const std::string &what)
    {
        ++g_checks;
        if (!ok) { ++g_failures; std::printf("  FAIL %s\n", what.c_str()); }
    }

    const char *RECIPE = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
        {"id":"mac-portable","platform":"test","app":"Insaniquarium Portable","paths":["/saves"],"include":["*.dat"],"processes":["insaniq"],
         "launch":{"exe":"{home}/ports/Insaniquarium.sh","args":"--fullscreen \"two words\"","waitProcess":"insaniq","env":{"SDL_VIDEODRIVER":"kmsdrm"}}}]})RCP";
    const char *RECIPE_NO_LAUNCH = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
        {"id":"mac-portable","platform":"test","app":"Insaniquarium Portable","paths":["/saves"],"include":["*.dat"]}]})RCP";

    // The cloud: a folder, which a test can switch off.
    class Service : public CloudService
    {
        public:
            explicit Service(gss::FileAccess &files) : m_files(files) {}
            bool down{false};
            std::atomic<bool> held{false};     // open() waits while set: a slow connection, for the things a player does meanwhile
            bool ready(std::string &) override { return true; }
            bool signed_in() override { return true; }
            std::unique_ptr<gss::Cloud> open(std::string &problem) override
            {
                while (held.load()) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
                if (down) { problem = "no connection"; return nullptr; }
                return std::make_unique<gss::FolderCloud>(m_files, "/cloud");
            }
            bool begin_sign_in(gss::DeviceCode &, std::string &) override { return false; }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Error; }
            void sign_out() override {}
            std::string name() const override { return "Google Drive"; }

        private:
            gss::FileAccess &m_files;
    };

    // One device: its own disk and app, the cloud and the clock shared. The game is a fake: a test says when it is running.
    struct Device
    {
        MemoryFiles disk;
        gss::ZlibCodec codec;
        Service service;
        Platform plat;
        std::unique_ptr<App> app;
        // the fake game
        bool running{false};
        int starts{0}, ended_calls{0};
        gss::LaunchSpec spec;
        std::string refuse;               // if not empty, starting fails with this
        bool processRunning{false};       // what any_running reports (a system that starts the game itself)
        std::string title;                // a title (a retail game, or a homebrew program's forwarder) that is running: its id, lower case
        bool titleRunning{false};

        Device(MemoryFiles &cloud, gss::FakeClock &clock, const std::string &name, const std::string &id, bool launching = true, bool detached = false, const char *recipe = RECIPE,
               bool addedGame = true, bool seedSaves = true) : service(cloud)
        {
            disk.put("/recipes", "insaniquarium.json", recipe);
            if (seedSaves)
            {
                disk.put("/saves", "users.dat", "Crab");
                disk.put("/saves", "user1.dat", "start of " + name);
            }
            plat.id = "test"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.browse_root = "/"; plat.controller_style = true;
            plat.home_dir = "/home/me";
            plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
            if (launching)
            {
                plat.launch_start = [this](const gss::LaunchSpec &s, std::string &error)
                {
                    if (!refuse.empty()) { error = refuse; return false; }
                    spec = s; running = true; ++starts; return true;
                };
                plat.launch_running = [this]() { return running; };
                plat.launch_ended   = [this]() { ++ended_calls; };
                plat.launch_detached = detached;
            }
            if (std::getenv("PLAY_LOG")) { plat.on_log = [name](const std::string &line) { std::printf("    [%s] %s\n", name.c_str(), line.c_str()); }; }
            plat.any_running = [this](const std::vector<std::string> &names)
            {
                for (const std::string &n : names) { if (!title.empty() && n == "title:" + title && titleRunning) { return true; } }
                return processRunning;
            };
            gss::Json cfg = gss::Json::object(), games = gss::Json::object(), g = gss::Json::object();
            g.set("location", "mac-portable").set("root", "/saves");
            if (addedGame) { games.set("insaniquarium", g); }
            cfg.set("games", games).set("device", name).set("keep", 5).set("carryover", true).set("device_id", id);
            disk.put("/data", "config.json", cfg.dump(true));
            if (addedGame) { disk.put("/data", "carryover.json", R"({"games":{"insaniquarium":{"choice":"pc"}}})"); }
            start();
        }
        void start() { app = std::make_unique<App>(plat); }
        void kill() { app.reset(); }     // the program is gone, whatever it was doing

        void pump(const std::function<bool()> &until, int ms = 8000)
        {
            for (int i = 0; i < ms / 2 && !until(); ++i)
            {
                app->update(0.016f);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        void settle() { pump([this]() { return app->quiet() && !app->busy(); }, 6000); }
        // "Give it a moment": until the app has nothing more to do on its own (idle for a short stretch), at most `ms`. Replaces fixed waits, which cost their
        // whole time whether or not anything was going on.
        bool wait(int ms)
        {
            int idle = 0;
            pump([this, &idle]() { idle = app->quiet() && !app->busy() ? idle + 1 : 0; return idle >= 25; }, ms);   // 25 passes of 2 ms+
            return idle >= 25;
        }
        void press(Key k) { app->handle(Event::press(k)); app->update(0.016f); }
        void play_from_home()                       // home screen -> the game -> "Play"
        {
            settle();
            while (app->screen_depth() > 1) { press(Key::Back); }
            press(Key::Down);                       // the cursor starts on the first game's cover; Play is one press down
            press(Key::Accept);                     // Play (or "Sync now" where this device cannot start the game)
        }
        std::string save() { std::string out; disk.read("/saves", "user1.dat", out); return out; }
        void set_save(const std::string &text) { disk.put("/saves", "user1.dat", text); }
        bool marker() { std::string t; return disk.read("/data", "play-insaniquarium.json", t); }
    };

    std::string cloud_key(MemoryFiles &cloud)
    {
        std::string library;
        if (!cloud.read("/cloud", "library.json", library)) { return {}; }
        gss::Json json;
        gss::Json::parse(library, json);
        return json.get("games").items().empty() ? std::string() : json.get("games").items()[0].get("id").str();
    }
    bool lock_exists(MemoryFiles &cloud, std::string *who = nullptr)
    {
        const std::string key = cloud_key(cloud);
        std::string text;
        if (key.empty() || !cloud.read("/cloud", "games/" + key + "/lock.json", text)) { return false; }
        if (who) { gss::Json json; gss::Json::parse(text, json); *who = json.get("deviceName").str(); }
        return true;
    }
    std::string cloud_save(MemoryFiles &cloud, const std::string &file = "user1.dat")
    {
        const std::string key = cloud_key(cloud);
        std::string out;
        saved_in_cloud(cloud, "games/" + key + "/current/saves/" + file, out);
        return out;
    }
} // namespace

// The scenarios below stand on their own, so they can be run in parts at the same time: PLAY_PART=2/4 runs every fourth one, starting with the second. Without it, all run.
bool part()
{
    static int next = 0;
    static const char *spec = std::getenv("PLAY_PART");
    int k = 1, n = 1;
    if (spec && (std::sscanf(spec, "%d/%d", &k, &n) != 2 || n < 1 || k < 1 || k > n)) { std::printf("PLAY_PART is not k/n\n"); std::exit(2); }
    return next++ % n == k - 1;
}

int main()
{
    // ---- the game screen offers Play only where this device can start the game and the recipe says how ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device with(cloud, clock, "Handheld", "dev-a");
        Device noHook(cloud, clock, "Handheld", "dev-a", false);
        Device noLaunch(cloud, clock, "Handheld", "dev-a", true, false, RECIPE_NO_LAUNCH);
        for (Device *d : {&with, &noHook, &noLaunch}) { d->settle(); }
        // The platform has no launcher, or the recipe says nothing: pressing Accept twice must not start anything.
        for (Device *d : {&noHook, &noLaunch}) { d->play_from_home(); d->settle(); check(d->starts == 0, "no launcher or no recipe launch: nothing starts"); }
    }

    // ---- the whole session: sync before, lock, start, wait, upload, release ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home();
        a.pump([&]() { return a.starts > 0; });
        check(a.starts == 1, "Play starts the game once");
        check(a.spec.exe == "/home/me/ports/Insaniquarium.sh", "the recipe's {home} became this device's home: " + a.spec.exe);
        check(a.spec.args == std::vector<std::string>{"--fullscreen", "two words"}, "the arguments were split like Carryover's");
        check(a.spec.env.count("SDL_VIDEODRIVER") == 1 && a.spec.wait_process == "insaniq", "environment and the process to wait for came along");
        check(a.marker(), "a play marker is kept on this device");
        std::string who;
        check(lock_exists(cloud, &who) && who == "Handheld", "the cloud says it is being played on this device");
        check(!cloud_key(cloud).empty(), "the game was registered in the shared library on the way");
        {
            std::string library;
            cloud.read("/cloud", "library.json", library);
            check(library.find("Insaniquarium.sh") != std::string::npos && library.find("\"waitProcess\"") != std::string::npos, "how to start the game is written into library.json for this device");
        }

        // while it plays, a change in the save is not uploaded by the scheduler
        a.set_save("played for a while");
        for (int i = 0; i < 40; ++i) { clock.time += 10; if (a.wait(20) && i >= 1) { break; } }
        check(cloud_save(cloud) != "played for a while", "the scheduler leaves the game's saves to the session while it is played");
        check(a.marker() && a.ended_calls == 0, "still playing after several minutes");

        a.set_save("final progress");
        a.running = false;                             // the game is closed
        a.pump([&]() { return !a.marker(); }, 8000);
        check(a.ended_calls == 1, "the platform was told the game is over");
        check(cloud_save(cloud) == "final progress", "the save was uploaded when the game closed");
        check(!lock_exists(cloud), "the lock was released");
        check(!a.marker(), "the marker is gone");
    }

    // ---- a newer save from another device is downloaded before the game starts ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a"), b(cloud, clock, "Switch", "dev-b", false);
        a.settle(); b.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); });   // a first session: "start of Handheld" goes up
        check(cloud_save(cloud) == "start of Handheld", "(setup) a's first save is on Drive");
        // b has the same save, syncs (nothing to do, but it is now in step), then plays on and syncs again
        auto b_sync = [&]()
        {
            b.settle(); while (b.app->screen_depth() > 1) { b.press(Key::Back); }
            b.press(Key::Down); b.press(Key::Accept);            // the game's own button: "Sync now" (b cannot play)
            for (int i = 0; i < 30; ++i) { clock.time += 5; if (b.wait(100) && i >= 1) { break; } }
            b.settle();
        };
        b.set_save("start of Handheld");
        b_sync();
        clock.time += 600;
        b.set_save("b played later");
        b_sync();
        check(cloud_save(cloud) == "b played later", "(setup) the other device's newer save is on Drive");
        clock.time += 600;
        const int before = a.starts;
        a.play_from_home();
        a.pump([&]() { return a.starts > before; }, 10000);
        check(a.starts == before + 1, "the game starts after the newer save was downloaded");
        check(a.save() == "b played later", "the newer save from the other device was put in place before the game started");
        a.running = false; a.pump([&]() { return !a.marker(); });
    }

    // ---- this device's saves are gone while Drive has them: "Delete the cloud saves", never "Keep this device" ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); });
        check(cloud_save(cloud) == "start of Handheld", "(setup) Drive has the save");
        a.disk.data.erase("/saves/users.dat"); a.disk.data.erase("/saves/user1.dat");
        const int before = a.starts;
        a.play_from_home();
        a.pump([&]() { return a.starts > before; }, 2500);
        a.wait(1500);
        check(a.starts == before && cloud_save(cloud) == "start of Handheld", "the conflict stops the game and changes nothing by itself");
        if (const char *shots = std::getenv("PLAY_SHOTS"))
        {
            for (const auto &[w, h] : {std::pair<int, int>{480, 320}, {1280, 720}})
            {
                Canvas canvas(w, h);
                a.app->update(0.016f); a.app->draw(canvas);
                write_bmp(canvas, std::string(shots) + "/delete-cloud-" + std::to_string(w) + ".bmp");
            }
        }
        a.press(Key::Right); a.press(Key::Accept);                 // one to the right of "Decide later" is "Delete the cloud saves"
        a.pump([&]() { return a.starts > before; }, 10000);
        check(cloud_save(cloud).empty(), "Drive's saves are deleted: " + cloud_save(cloud));
        check(a.starts == before + 1, "and the game starts");
        a.running = false; a.pump([&]() { return !a.marker(); });
    }

    // ---- "Cancel upload" after the game, and "Cancel sync" while a "Sync all" runs ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.set_save("progress from the game");
        a.service.held = true;                        // the connection is slow when the game ends
        a.running = false;
        for (int i = 0; i < 40; ++i) { a.app->update(0.016f); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        a.press(Key::Back);                           // "Cancel upload"
        a.service.held = false;
        a.pump([&]() { return !a.marker(); }, 10000);
        check(!a.marker() && !lock_exists(cloud), "a cancelled upload ends the session and releases the game");
        check(cloud_save(cloud) == "start of Handheld" && a.save() == "progress from the game", "and nothing was uploaded: " + cloud_save(cloud));

        // it stays cancelled: the background sync, however often it looks, does not send it after all
        const auto background = [&]() { for (int i = 0; i < 12; ++i) { clock.time += 600; a.wait(200); } };
        a.wait(500);
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.app->sync_now();
        background();
        check(cloud_save(cloud) == "start of Handheld", "the background sync leaves a cancelled upload alone: " + cloud_save(cloud));
        a.kill(); a.start();                          // ... and after the program was closed and opened again
        background();
        check(cloud_save(cloud) == "start of Handheld", "also after a restart: " + cloud_save(cloud));
        a.set_save("played again, elsewhere");        // the saves change: a new matter
        a.pump([&]() { clock.time += 30; return cloud_save(cloud) == "played again, elsewhere"; }, 10000);
        check(cloud_save(cloud) == "played again, elsewhere", "a later change is synced by itself as before: " + cloud_save(cloud));
        a.set_save("progress from the game");
        a.pump([&]() { clock.time += 30; return cloud_save(cloud) == "progress from the game"; }, 10000);
        a.set_save("start of Handheld"); a.pump([&]() { clock.time += 30; return cloud_save(cloud) == "start of Handheld"; }, 10000);
        a.wait(500);
        a.set_save("progress from the game");
        a.service.held = true;
        a.press(Key::Alt2);                           // "Sync all"
        for (int i = 0; i < 20; ++i) { a.app->update(0.016f); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        Canvas canvas(480, 320);
        a.app->update(0.016f); a.app->draw(canvas);
        a.press(Key::Alt2);                           // the same button is now "Cancel sync"
        a.service.held = false;
        a.wait(3000);
        check(cloud_save(cloud) == "start of Handheld", "a cancelled Sync all uploads nothing: " + cloud_save(cloud));
        a.app->draw(canvas);
        a.press(Key::Alt2);                           // and "Sync all" again does it
        a.pump([&]() { return cloud_save(cloud) == "progress from the game"; }, 10000);
        check(cloud_save(cloud) == "progress from the game", "the next Sync all uploads it: " + cloud_save(cloud));
    }

    // ---- renaming a game: here, into the shared library, and picking up a rename made elsewhere ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        const auto library_name = [&cloud]()
        {
            std::string text; cloud.read("/cloud", "library.json", text);
            gss::Json json; gss::Json::parse(text, json);
            return json.get("games").items().empty() ? std::string() : json.get("games").items()[0].get("name").str();
        };
        std::string error;
        const std::string libraryId = carryover_library_id(a.app->model(), "insaniquarium");
        check(!libraryId.empty() && carryover_rename_game(a.app->model(), "insaniquarium", libraryId, "Fish Tank", error), "rename: " + error);
        a.app->model().reload_recipes();
        check(library_name() == "Fish Tank" && a.app->model().find("insaniquarium")->recipe.name == "Fish Tank", "the new name is in the shared library and shown here: " + library_name());

        // the PC renames it: the next sync that looks at the library shows the new name
        std::string text; cloud.read("/cloud", "library.json", text);
        const size_t at = text.find("Fish Tank");
        check(at != std::string::npos, "the name is in library.json");
        text.replace(at, 9, "Aquarium!");
        cloud.write("/cloud", "library.json", text);
        clock.time += 8 * 24 * 3600;                 // the device's record of the game is old enough to be read again
        a.set_save("played later");
        a.press(Key::Alt2);                           // "Sync all"
        a.pump([&]() { return a.app->model().find("insaniquarium")->recipe.name == "Aquarium!"; }, 10000);
        check(a.app->model().find("insaniquarium")->recipe.name == "Aquarium!", "a rename made on the PC is picked up: " + a.app->model().find("insaniquarium")->recipe.name);
    }

    // ---- "Back up saves to the cloud" can be turned off, and then an upload makes no backup ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        check(a.app->model().keep() == 5, "(setup) backups are on");
        a.app->model().config.set("keep", 0);
        check(a.app->model().keep() == 0 && a.app->model().settings().keep == 0, "off is kept as 0");
        a.app->model().config.set("carryover", false);
        check(a.app->model().keep() == 5, "the layout without backups settings keeps its versions");
    }

    // ---- cloud backups off: the copy a download keeps on this device is listed under Backups, can be restored and deleted, and cannot be pinned ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        clock.time = 1795000000;
        Device a(cloud, clock, "Handheld", "dev-a", false), b(cloud, clock, "Switch", "dev-b", false, false, RECIPE, true, false);
        a.settle();
        a.app->model().config.set("keep", 0);
        b.app->model().config.set("keep", 0);
        a.set_save("day 1");
        clock.time += 60; a.app->sync_now(); a.settle();
        b.app->sync_now(); b.pump([&]() { return b.save() == "day 1"; }, 6000);
        clock.time += 100;
        b.set_save("day 2");
        b.app->sync_now(); b.pump([&]() { return cloud_save(cloud) == "day 2"; }, 6000); b.settle();
        clock.time += 100;
        a.app->sync_now(); a.pump([&]() { return a.save() == "day 2"; }, 6000); a.settle();
        auto copies = [&]() { std::lock_guard<std::recursive_mutex> guard(a.disk.lock); int n = 0; for (const auto &entry : a.disk.data) { if (entry.first.find("/carryover/safety/") != std::string::npos && entry.first.find("_safety.zip") != std::string::npos) { ++n; } } return n; };
        auto in_cloud = [&](const std::string &ending) { std::lock_guard<std::recursive_mutex> guard(cloud.lock); int n = 0; for (const auto &entry : cloud.data) { if (entry.first.find(ending) != std::string::npos) { ++n; } } return n; };
        check(a.save() == "day 2" && copies() == 1 && in_cloud("/backups/") == 0, "(setup) the download kept a copy on the device and none on Drive: copies=" + std::to_string(copies()));
        clock.time += 100;
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::Accept);
        a.press(Key::Down); a.press(Key::Down);
        a.press(Key::Accept);
        a.wait(1500);
        a.press(Key::Accept);                       // the copy: what to do with it
        a.pump([&]() { return false; }, 200);
        a.press(Key::Accept);                       // "Restore it"
        a.pump([&]() { return false; }, 200);
        a.press(Key::Right); a.press(Key::Accept);  // "Restore" in the question
        a.pump([&]() { return cloud_save(cloud) == "day 1" && a.save() == "day 1"; }, 8000);
        check(cloud_save(cloud) == "day 1" && a.save() == "day 1", "the copy kept on this device is restored here and on Drive");
        check(in_cloud("_local.zip") == 1, "what the device had is backed up first, though backups are off");
        a.pump([&]() { return a.app->screen_depth() == 4; }, 5000);
        a.press(Key::Accept);                       // the "Restored" message
        a.pump([&]() { return false; }, 1500);      // the list is read again: the new backup, then the copy
        a.press(Key::Down);
        a.press(Key::Accept);
        a.pump([&]() { return false; }, 200);
        a.press(Key::Down); a.press(Key::Accept);   // the second choice is "Delete it": there is no pin for a copy on this device
        a.pump([&]() { return false; }, 200);
        a.press(Key::Right); a.press(Key::Accept);
        a.pump([&]() { return copies() == 0; }, 6000);
        check(copies() == 0 && in_cloud("_local.zip") == 1, "the copy on this device can be deleted, and nothing on Drive goes with it: copies=" + std::to_string(copies()));
    }

    // ---- both devices changed the save: the player chooses before the game starts ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a"), b(cloud, clock, "Switch", "dev-b", false);
        a.settle(); b.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); });
        auto b_sync = [&]()
        {
            b.settle(); while (b.app->screen_depth() > 1) { b.press(Key::Back); }
            b.press(Key::Down); b.press(Key::Accept);            // its button on the cover: "Sync now" (b cannot play)
            for (int i = 0; i < 30; ++i) { clock.time += 5; if (b.wait(100) && i >= 1) { break; } }
            b.settle();
        };
        b.set_save("start of Handheld"); b_sync();
        clock.time += 600;
        b.set_save("b's version"); b_sync();                       // b uploads
        a.set_save("a's version");                                 // and a changed it too, without syncing
        clock.time += 600;
        const int before = a.starts;
        a.play_from_home();
        a.pump([&]() { return a.starts > before; }, 2500);
        check(a.starts == before, "a conflict stops the game from starting until the player chooses");
        check(a.save() == "a's version", "(setup) nothing was replaced while the prompt is up");
        a.wait(1500);                      // (it takes a moment to look at both sides before it asks)
        if (const char *shots = std::getenv("PLAY_SHOTS"))
        {
            for (const auto &[w, h] : {std::pair<int, int>{480, 320}, {720, 480}})
            {
                Canvas canvas(w, h);
                a.app->update(0.016f); a.app->draw(canvas);
                write_bmp(canvas, std::string(shots) + "/play-conflict-" + std::to_string(w) + ".bmp");
            }
        }
        a.press(Key::Back);                                        // B is "Skip sync and play", as in Carryover (so is A: the prompt starts on it)
        a.pump([&]() { return a.starts > before; }, 8000);
        check(a.starts == before + 1 && a.save() == "a's version" && cloud_save(cloud) == "b's version", "skip sync and play: the game starts and neither side is touched");
        a.running = false;
        a.pump([&]() { return !a.marker(); }, 10000);
        a.wait(500);
        check(a.save() == "a's version" && cloud_save(cloud) == "b's version" && !lock_exists(cloud), "after the game both are still there and the game is released: " + cloud_save(cloud));
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        const int again = a.starts;
        a.play_from_home();                                        // play again: the same prompt
        a.pump([&]() { return a.starts > again; }, 2500);
        a.wait(1500);                      // (it takes a moment to look at both sides before it asks)
        a.press(Key::Right); a.press(Key::Accept);                 // one to the right of "Skip sync and play" is "Keep this device"
        a.pump([&]() { return a.starts > again; }, 10000);
        check(a.starts == again + 1, "after choosing, the game starts: starts=" + std::to_string(a.starts) + " before=" + std::to_string(again) + " depth=" + std::to_string(a.app->screen_depth()));
        check(a.save() == "a's version", "the chosen save is the one played");
        a.running = false; a.pump([&]() { return !a.marker(); });
        check(cloud_save(cloud) == "a's version", "and it is what is uploaded at the end");
    }

    // ---- another device has the game open: the player is asked ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); });
        const std::string key = cloud_key(cloud);
        check(!key.empty(), "(setup) the game is registered");
        cloud.put("/cloud", "games/" + key + "/lock.json", gss::carryover::write_lock(gss::carryover::Lock{"dev-b", "Switch", gss::carryover::format_time(clock.now())}));
        const int before = a.starts;
        a.play_from_home();
        a.pump([&]() { return a.starts > before; }, 1500);
        check(a.starts == before, "with another device's lock the game does not start by itself");
        a.press(Key::Down); a.press(Key::Accept);                                   // Cancel
        a.settle();
        check(a.starts == before, "Cancel does not start the game");
        check(lock_exists(cloud) && !a.marker(), "Cancel leaves the other device's lock alone and no session behind");
        a.play_from_home();
        a.wait(1500);
        a.press(Key::Up); a.press(Key::Accept);                                     // Play here anyway (the question starts on Cancel)
        a.pump([&]() { return a.starts > before; }, 8000);
        check(a.starts == before + 1, "\"Play here anyway\" starts the game");
        a.running = false; a.pump([&]() { return !a.marker(); });
        check(!lock_exists(cloud), "the lock is released at the end");
    }

    // ---- a game that cannot be started leaves nothing behind ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.refuse = "The game's launcher is missing.";
        a.settle();
        a.play_from_home();
        a.wait(1500);
        a.settle();
        check(a.starts == 0, "a refused start is not a start");
        check(!a.marker(), "no session marker is left behind");
        check(!lock_exists(cloud), "no lock is left behind");
    }

    // ---- the cloud is down when the game closes: the next program that runs finishes the session ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        check(lock_exists(cloud), "(setup) locked while playing");
        a.set_save("played offline at the end");
        a.service.down = true;
        a.running = false;
        a.pump([&]() { return a.ended_calls == 1; });
        a.wait(600);
        check(cloud_save(cloud) != "played offline at the end", "nothing was uploaded while the cloud was down");
        check(a.marker(), "the marker stays so the session can be finished later");
        a.service.down = false;
        clock.time += 120;
        a.pump([&]() { return !a.marker(); }, 30000);
        check(cloud_save(cloud) == "played offline at the end", "when the cloud is back the save is uploaded");
        check(!lock_exists(cloud) && !a.marker(), "and the session is finished: lock released, marker cleared");
    }

    // ---- the app is killed while the game runs: nobody is looking after the session, and the game closes ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.kill();
        a.set_save("played while the app was gone");
        // within the grace time (and with the game still running) nothing happens
        a.processRunning = true;
        a.start();
        clock.time += 30;
        a.wait(800);
        check(a.marker() && lock_exists(cloud), "a fresh session is not taken over");
        clock.time += 600;
        a.wait(800);
        check(a.marker() && lock_exists(cloud), "while the game is still running the session is not finished, however long it takes");
        a.processRunning = false;                                 // the game closes
        for (int i = 0; i < 40 && a.marker(); ++i) { clock.time += 5; a.pump([&]() { return !a.marker(); }, 100); }
        a.pump([&]() { return !a.marker(); }, 8000);
        check(cloud_save(cloud) == "played while the app was gone", "the next program uploaded the save");
        check(!lock_exists(cloud) && !a.marker(), "released the lock and cleared the marker");
    }

    // ---- a Switch title is started by its title id, with no launch settings in the recipe, and the app ends so the system can start it ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *title = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
            {"id":"mac-portable","platform":"test","app":"Insaniquarium","paths":["nxsave:0100e65002bb8000"],"include":["*.dat"]}]})RCP";
        Device a(cloud, clock, "Switch", "dev-s", true, true, title);
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        check(a.starts == 1 && a.spec.switch_title() == "0100E65002BB8000", "the title id of the save is what is started: " + a.spec.exe);
        a.pump([&]() { return a.app->wants_quit(); }, 2000);
        check(a.app->wants_quit(), "the app ends so the system can start the game");
    }

    // ---- Carryover's client way: the games come from the shared library, and a game joins the one the PC set up, whatever the names and ids ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        // The PC's own game: not from Steam (no store id), its own name, its own odd folder.
        const char *pcRecipe = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium (my copy)","locations":[
            {"id":"mac-portable","platform":"test","app":"My copy","paths":["/saves"],"include":["*.dat"]}]})RCP";
        Device pc(cloud, clock, "Desktop", "dev-pc", false, false, pcRecipe);
        pc.settle();
        for (int i = 0; i < 20; ++i) { clock.time += 10; if (pc.wait(30) && i >= 1) { break; } }
        pc.settle();
        const std::string gameId = cloud_key(cloud);
        check(!gameId.empty() && cloud_save(cloud) == "start of Desktop", "(setup) the PC's game is in the shared library and its save is on Drive");

        auto link_of = [](Device &d, const std::string &recipeId, const char *field)
        {
            std::string text;
            gss::Json json;
            d.disk.read("/data", "carryover.json", text);
            gss::Json::parse(text, json);
            return json.get("games").get(recipeId).get(field).str();
        };
        auto add_from_library = [&](Device &d)
        {
            d.settle();
            d.press(Key::Accept);                                    // "Add your first game"
            d.wait(2500);                    // the shared library is read
            check(d.app->screen_depth() == 2, "(setup) the Add screen is open");
            d.press(Key::Accept);                                    // the first row: the PC's game, from the library
            d.wait(400);
            check(d.app->screen_depth() == 2, "choosing a library game carries on to \"where are its saves\"");
        };
        auto finish_add = [&](Device &d, const std::string &recipeId, const std::string &locationId)
        {
            gss::Json cfg;
            std::string text;
            d.disk.read("/data", "config.json", text);
            gss::Json::parse(text, cfg);
            gss::Json games = gss::Json::object(), entry = gss::Json::object();
            entry.set("location", locationId).set("root", "/saves");
            games.set(recipeId, entry);
            cfg.set("games", games);
            d.disk.put("/data", "config.json", cfg.dump(true));      // what choosing the folder and "Add game" writes
            d.kill(); d.start();
            for (int i = 0; i < 30 && d.save().empty(); ++i) { clock.time += 10; d.pump([&]() { return !d.save().empty(); }, 100); }
        };
        auto library_games = [&]()
        {
            std::string library;
            cloud.read("/cloud", "library.json", library);
            gss::Json lib;
            gss::Json::parse(library, lib);
            return lib;
        };

        // (A) The handheld knows nothing of this game: a recipe is made from the library's entry, and the folder is the player's to choose.
        {
            const char *other = R"RCP({"schema":1,"id":"hollow-knight","name":"Hollow Knight","locations":[{"id":"hk","platform":"test","app":"HK","paths":["/hk"],"include":["*.dat"]}]})RCP";
            Device hh(cloud, clock, "Handheld", "dev-hh", false, false, other, false, false);
            add_from_library(hh);
            check(link_of(hh, "insaniquarium-my-copy", "link_game_id") == gameId, "the choice is remembered as a link to exactly that game");
            check(link_of(hh, "insaniquarium-my-copy", "choice") == "pc", "and it is kept the way the library keeps it (shared with the PC)");
            std::string made;
            gss::Json madeJson;
            check(hh.disk.read("/data/recipes", "insaniquarium-my-copy.json", made) && gss::Json::parse(made, madeJson) && madeJson.get("locations").items().size() == 1
                  && madeJson.get("locations").items()[0].get("include").items().size() == 1 && madeJson.get("locations").items()[0].get("include").items()[0].str() == "*.dat", "a recipe was made with the filters the PC set for the game");
            finish_add(hh, "insaniquarium-my-copy", "lib-test");
            check(hh.save() == "start of Desktop", "the first sync downloaded the PC's save");
            const gss::Json lib = library_games();
            check(lib.get("games").items().size() == 1, "there is still one game in the library: it joined the PC's, it did not make a second");
            const gss::Json &g = lib.get("games").items()[0];
            check(g.get("name").str() == "Insaniquarium (my copy)" && g.get("storeAppId").str().empty(), "the PC's name, and its lack of a store id, were not overwritten");
            check(g.get("devices").get("dev-hh").get("paths").get("saves").str() == "/saves" && g.get("devices").get("dev-pc").get("paths").get("saves").str() == "/saves", "this device's folder is in the game's entry, the PC's is as it was");
        }
        // (B) The handheld has a recipe for the game under the same name (the player's own version): it is used, so what it knows (launch, conversions) comes along.
        {
            const char *mine = R"RCP({"schema":1,"id":"insaniquarium-hh","name":"Insaniquarium (my copy)","locations":[
                {"id":"port","platform":"test","app":"My handheld port","paths":["/saves"],"include":["*.dat"],"launch":{"exe":"/ports/Insaniquarium.sh"}}]})RCP";
            Device hh2(cloud, clock, "Handheld two", "dev-hh2", true, false, mine, false, false);
            add_from_library(hh2);
            check(link_of(hh2, "insaniquarium-hh", "link_game_id") == gameId, "a recipe here for the same game is the one added, linked to the library's game");
            std::vector<gss::FileEntry> made;
            hh2.disk.list("/data/recipes", made);
            check(made.empty(), "so no second recipe was made");
            finish_add(hh2, "insaniquarium-hh", "port");
            check(hh2.save() == "start of Desktop", "its first sync downloaded the PC's save too");
            check(library_games().get("games").items().size() == 1, "still one game in the library, now on three devices");
        }
    }

    // ---- the games installed on a console can be added with no recipe; a recipe that knows a title is used for it ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *known = R"RCP({"schema":1,"id":"stardew-valley","name":"Stardew Valley","locations":[
            {"id":"switch-save","platform":"test","group":"pc","app":"Switch","paths":["nxsave:0100E65002BB8000"],"include":["*/*"]}]})RCP";
        Device sw(cloud, clock, "Switch", "dev-s", true, true, known, false, false);
        sw.plat.list_titles = [](std::vector<TitleInfo> &out, std::string &)
        {
            out = {{"0100E65002BB8000", "Stardew Valley"}, {"0100ABCDEF012000", "Some Homebrew Shortcut"}, {"01006F8002326000", "Animal Crossing: New Horizons"}};
            return true;
        };
        sw.kill(); sw.start();
        sw.settle();
        sw.press(Key::Accept);                                   // "Add your first game"
        sw.wait(2500);                   // (the shared library is read: nothing there)
        check(sw.app->screen_depth() == 2, "(setup) the Add screen is open");
        sw.press(Key::Accept);                                   // "From the Switch menu"
        sw.pump([&]() { return sw.app->screen_depth() == 3; }, 3000);
        check(sw.app->screen_depth() == 3, "the console's games are listed");
        sw.press(Key::Accept);                                   // the first by name: Animal Crossing, which no recipe knows
        sw.wait(600);
        check(sw.app->screen_depth() == 3, "then it asks where the game keeps its saves");
        sw.press(Key::Accept);                                   // "The console's own save data" (what a retail game is asked first)
        sw.wait(600);
        check(sw.app->screen_depth() == 3, "the console's own save data goes straight to the confirmation (there is no folder to choose): the question is up");
        std::string made;
        gss::Json recipe;
        check(sw.disk.read("/data/recipes", "animal-crossing-new-horizons.json", made) && gss::Json::parse(made, recipe), "a recipe was made for it, with no help");
        const gss::Json &loc = recipe.get("locations").items().empty() ? recipe : recipe.get("locations").items()[0];
        check(loc.get("paths").items().size() == 1 && loc.get("paths").items()[0].str() == "nxsave:01006F8002326000" && loc.get("platform").str() == "test", "its save is the title's save data");
        check(loc.get("group").str().empty(), "it does not say which group: the console's own save data is the console's copy by the rule");
        sw.press(Key::Right); sw.press(Key::Accept);             // "Add game"
        sw.wait(600);
        std::string cfgText;
        gss::Json cfg;
        sw.disk.read("/data", "config.json", cfgText);
        gss::Json::parse(cfgText, cfg);
        check(cfg.get("games").get("animal-crossing-new-horizons").get("root").str() == "nxsave:01006F8002326000", "the game was added with its save data as the place");
        sw.press(Key::Back);
        sw.settle();
        while (sw.app->screen_depth() > 1) { sw.press(Key::Back); }
        // adding another: the one already added is no longer offered, and the one a recipe knows uses that recipe
        sw.press(Key::Right); sw.press(Key::Accept);             // the "Add game" tile (the library now has the added game, then that tile)
        sw.wait(1500);
        const int depthAtAdd = sw.app->screen_depth();
        check(depthAtAdd == 2, "(setup) the Add screen is open again");
        sw.press(Key::Accept);
        sw.pump([&]() { return sw.app->screen_depth() == 3; }, 3000);
        check(sw.app->screen_depth() == 3, "the list opens again");
        sw.press(Key::Down);                                     // past "Some Homebrew Shortcut"? the first now is that one, then Stardew
        sw.press(Key::Accept);
        sw.wait(600);
        sw.press(Key::Accept);                                   // its saves: the console's own save data
        sw.wait(600);
        std::vector<gss::FileEntry> files;
        sw.disk.list("/data/recipes", files);
        bool ownRecipeForStardew = false;
        for (const gss::FileEntry &f : files) { if (f.path.find("stardew") != std::string::npos) { ownRecipeForStardew = true; } }
        check(!ownRecipeForStardew, "a title a recipe knows (Stardew) uses that recipe: none was made beside it");
        check(sw.app->screen_depth() == 3, "and it asks to confirm adding it");
    }

    // ---- leaving: + quits from anywhere, as homebrew does; on the on-screen keyboard it only finishes typing ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Desktop", "dev-q", false, false);
        d.settle();
        d.press(Key::Back);
        d.wait(200);
        check(d.app->screen_depth() == 1 && !d.app->wants_quit(), "B on the main screen does nothing");
        d.press(Key::Menu);
        check(d.app->wants_quit(), "+ on the main screen leaves");
        Device deep(cloud, clock, "Desktop", "dev-r", false, false);
        deep.settle();
        deep.press(Key::Accept);                                 // a game's page
        deep.wait(400);
        check(deep.app->screen_depth() > 1, "(setup) a screen deeper");
        deep.press(Key::Menu);
        check(deep.app->wants_quit(), "+ leaves from a deeper screen too");
    }

    // ---- adding a game another device already has: its folder's ending is shown, and a folder of the same name here is offered first ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *pcRecipe = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium (my copy)","locations":[
            {"id":"mac-portable","platform":"test","app":"My copy","paths":["/saves"],"include":["*.dat"]}]})RCP";
        Device pc(cloud, clock, "Desktop", "dev-pc", false, false, pcRecipe);
        pc.settle();
        for (int i = 0; i < 20; ++i) { clock.time += 10; if (pc.wait(30) && i >= 1) { break; } }
        pc.settle();

        const char *other = R"RCP({"schema":1,"id":"hollow-knight","name":"Hollow Knight","locations":[{"id":"hk","platform":"test","app":"HK","paths":["/hk"],"include":["*.dat"]}]})RCP";
        Device hh(cloud, clock, "Handheld", "dev-hh", false, false, other, false, false);
        hh.kill();
        hh.plat.save_search_roots = {"/ports"};
        // two folders of the right name in the port's own folder, one with a save in it; and one in another game's folder, which is none of our business
        hh.disk.put("/ports/insaniquarium/old/saves", "readme.txt", "x");
        hh.disk.put("/ports/insaniquarium/conf/saves", "user1.dat", "played on the handheld");
        hh.disk.put("/ports/othergame/saves", "user1.dat", "not this game");
        hh.start();
        hh.settle();
        hh.press(Key::Accept);                                    // "Add your first game"
        hh.wait(2500);
        hh.press(Key::Accept);                                    // the PC's game, from the library
        hh.wait(2500);                                            // Drive is looked at and this device searched

        {
            Model model(hh.plat);
            model.load();
            const std::vector<gss::carryover::Elsewhere> others{{"Desktop", "/home/pc/Games/Insaniquarium/saves"}};
            const GameEntry *game = model.find("insaniquarium-my-copy");
            check(game != nullptr, "(setup) the library game has a recipe here now");
            if (game)
            {
                const std::vector<std::string> found = find_same_folders(model, *game, others);
                check(found.size() == 2 && std::find(found.begin(), found.end(), "/ports/insaniquarium/conf/saves") != found.end() && std::find(found.begin(), found.end(), "/ports/othergame/saves") == found.end(),
                      "folders of the same name are found in the game's own folder only: " + std::to_string(found.size()));
                check(save_files_in(model, "/ports/insaniquarium/conf/saves", {"*.dat"}, {}) == 1 && save_files_in(model, "/ports/insaniquarium/old/saves", {"*.dat"}, {}) == 0, "and how many saves each holds is known");
            }
            check(folder_tail("/Users/me/Library/Application Support/InsaniquariumPortable/userdata", 2) == ".../InsaniquariumPortable/userdata" && folder_name("C:\\Games\\X\\userdata") == "userdata"
                  && folder_tail("nxsave:0100E65002BB8000") == "the console's own save data", "the ending of a path is what is shown");
        }
        if (const char *dir = std::getenv("SHOT_DIR"))
        {
            for (const auto &[w, h] : {std::pair<int, int>{720, 480}, std::pair<int, int>{480, 320}})
            {
                Canvas canvas(w, h);
                hh.app->update(0.016f); hh.app->draw(canvas);
                write_bmp(canvas, std::string(dir) + "/elsewhere-" + std::to_string(w) + ".bmp");
            }
        }
        hh.press(Key::Accept);                                    // the first folder offered
        hh.wait(300);
        check(hh.app->screen_depth() == 3, "choosing it asks to confirm");
        hh.press(Key::Right);
        hh.press(Key::Accept);                                    // "Add game"
        hh.wait(1500);
        std::string text;
        gss::Json cfg;
        hh.disk.read("/data", "config.json", text);
        gss::Json::parse(text, cfg);
        check(cfg.get("games").get("insaniquarium-my-copy").get("root").str() == "/ports/insaniquarium/conf/saves",
              "the folder offered first is the one of the same name that has saves: " + cfg.get("games").get("insaniquarium-my-copy").get("root").str());
    }

    // ---- on a Switch the shared library offers only what can work there; a shortcut's title maps to the recipe that starts it ----
    if (part())
    {
        MemoryFiles disk, cloud; gss::FakeClock clock; gss::ZlibCodec codec;
        Service service(cloud);
        Platform plat;
        plat.id = "switch"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
        disk.put("/recipes", "stardew.json", R"RCP({"schema":1,"id":"stardew-valley","name":"Stardew Valley","links":{"steam":413150},"locations":[
            {"id":"switch-save","platform":"switch","group":"pc","app":"Switch","paths":["nxsave:0100E65002BB8000"],"include":["*/*"]}]})RCP");
        disk.put("/recipes", "port.json", R"RCP({"schema":1,"id":"port","name":"A Port","locations":[
            {"id":"switch-nx","platform":"switch","app":"Port","paths":["sdmc:/switch/port/saves"],"include":["*.dat"],"launch":{"exe":"switch:0100ABCDEF012000"}}]})RCP");
        disk.put("/data", "config.json", R"({"device":"Switch","carryover":true,"device_id":"switch-1","games":{}})");
        cloud.put("/cloud", "library.json", R"LIB({"version":2,"games":[
          {"id":"c1","name":"Celeste","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/c"}}}},
          {"id":"s1","name":"Stardew Valley","storeAppId":"413150","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/s"}}}},
          {"id":"m1","name":"Mario Kart 8 Deluxe","emulators":[{"emulatorId":"eden","slots":[{"key":"saves","label":"Saves"}]}],"devices":{"pc-1":{"deviceName":"Desktop","emulators":{"eden":{"paths":{"saves":"/e"}}}}}},
          {"id":"z1","name":"Zelda","emulators":[{"emulatorId":"console","slots":[{"key":"saves","label":"Saves"}]}],"devices":{"switch-0":{"deviceName":"Other Switch","emulators":{"console":{"paths":{"saves":"nxsave:1"}}}}}}],
          "emulators":[{"id":"eden","name":"Eden","preset":"eden","devices":{}},{"id":"console","name":"Nintendo Switch (console)","platforms":["switch"],"devices":{}}],
          "devices":{"pc-1":{"name":"Desktop","platform":"linux"},"switch-0":{"name":"Other Switch","platform":""}}})LIB");
        Model model(plat);
        model.load();
        gss::FolderCloud fc(cloud, "/cloud");
        std::vector<LibraryChoice> rows;
        std::string error;
        check(carryover_library_choices(model, fc, added_games(model), rows, error), "the library can be read");
        std::string names;
        for (const LibraryChoice &r : rows) { names += r.name + (r.emulator_name.empty() ? "" : " [" + r.emulator_name + "]") + "; "; }
        auto has = [&](const std::string &needle) { return names.find(needle) != std::string::npos; };
        check(has("Stardew Valley;"), "a PC game that a recipe here maps to the console is offered: " + names);
        check(has("Zelda [Nintendo Switch (console)]"), "another console's own copy is offered");
        check(has("Celeste;"), "a PC game from the library is offered on a console as a homebrew version of it");
        check(!has("Eden"), "an emulator that runs on other devices is not offered on a console");

        std::string id;
        bool added = true;
        check(title_recipe(model, "0100abcdef012000", id, added) && id == "port" && !added, "a homebrew shortcut's title maps to the recipe that starts it");
        check(title_hint(model, "0100ABCDEF012000") == "homebrew", "and is labelled homebrew in the list");
        check(title_hint(model, "0100E65002BB8000") == "shared with the PC's save", "a title a recipe maps to the PC says so");
        check(title_hint(model, "01006F8002326000").empty(), "a title nothing knows says nothing: it is kept as the console's own copy");
    }

    // ---- the shared library's games that are not set up here are listed, kept for the next (offline) start, and "Set up" leads to that very game ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        cloud.put("/cloud", "library.json", R"LIB({"version":2,"games":[
          {"id":"c1","name":"Celeste","storeAppId":"504230","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/c"}}}},
          {"id":"i1","name":"Insaniquarium Deluxe","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/i"}}}},
          {"id":"t1","name":"Thrown Away","deleted":true,"deletedAt":"2026-12-01T00:00:00Z","slots":[{"key":"saves","label":"Saves"}],"devices":{}}],
          "devices":{"pc-1":{"name":"Desktop","platform":"linux"}}})LIB");
        Device d(cloud, clock, "Handheld", "dev-h", false);
        d.disk.put("/celeste/Saves", "0.celeste", "summit");
        d.settle(); d.wait(2000);
        auto names = [&]() { std::string out; for (const SharedGame &g : shared_games(d.app->model())) { out += g.name + ";"; } return out; };
        check(names() == "Celeste;", "the game not set up here is listed; the added one and the deleted one are not: " + names());
        std::string text;
        check(d.disk.read("/data", "shared-games.json", text), "the list is kept on the device");
        d.kill(); d.service.down = true; d.start();
        d.wait(500);
        check(names() == "Celeste;", "and is there again without a connection: " + names());
        d.kill(); d.service.down = false; d.start();
        d.settle(); d.wait(1500);
        const SharedGame *found = find_shared(d.app->model(), "shared:c1");
        check(found && found->ways.size() == 1, "it is found by its key");
        if (found)
        {
            std::string error;
            const std::string id = carryover_recipe_for(d.app->model(), found->ways[0], error);
            check(!id.empty(), "setting it up makes the game here: " + error);
            check(names() == "Celeste;", "until its folder is chosen it still needs setting up: " + names());
            const GameEntry *g = d.app->model().find(id);
            if (g && g->location) { d.app->model().set_root(id, g->location->id, "/celeste/Saves"); d.app->model().revision++; }
            check(names().empty(), "then it is this device's game: " + names());
            clock.time += 5;
            d.settle(); d.wait(2000);
            std::string up;
            check(saved_in_cloud(cloud, "games/c1/current/saves/0.celeste", up) && up == "summit", "and its saves go to that very game on Drive");
            d.app->model().remove_game(id);
            d.wait(1500);
            check(names() == "Celeste;", "no longer synced here, it needs setting up again: " + names());
        }
    }

    // ---- the known save locations of a game: looked at on this device, and one added as a location of its own with its filters ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-h", false);
        d.disk.put("/recipes", "games.tsv", "# gss-gamedb 1: a small test file\nInsaniquarium Deluxe\t3320\t<home>/insaniq/none|<home>/insaniq/empty|<home>/insaniq/tanks/*.tank\n");
        d.disk.put("/home/me/insaniq/tanks", "a.tank", "fish"); d.disk.put("/home/me/insaniq/tanks", "log.txt", "x"); d.disk.put("/home/me/insaniq/empty/sub", "x", "x");
        d.disk.data.erase("/home/me/insaniq/empty/sub/x"); d.disk.roots.insert("/home/me/insaniq/empty");
        d.settle(); d.wait(1500);
        Model &m = d.app->model();
        const SuggestResult r = suggest_saves(m, "", "insaniquarium deluxe");
        check(r.matched == "Insaniquarium Deluxe" && r.suggestions.size() == 3, "the game and its places are known: " + std::to_string(r.suggestions.size()));
        if (r.suggestions.size() == 3)
        {
            check(r.suggestions[0].files == 1 && r.suggestions[0].include == std::vector<std::string>{"*.tank"}, "the one with saves comes first, counting only what its filter lets through");
            check(suggestion_state(r.suggestions[0], 0).compare(0, 14, "found - 1 file") == 0, suggestion_state(r.suggestions[0], 0));
            check(suggestion_state(r.suggestions[1], 0) == "Folder exists, no saves" && suggestion_state(r.suggestions[2], 0) == "Not on this device", "then the folder without saves, then the one that is not there");
            check(suggest_saves(m, "", "Something Else").matched.empty(), "a game it does not know has none");
            const std::string libraryId = carryover_library_id(m, "insaniquarium");
            std::string error;
            check(carryover_add_save_location(m, "insaniquarium", libraryId, "tanks", r.suggestions[0].folder, error, {"*.tank", "*.tank/**"}), "it is added as another location: " + error);
            std::vector<SaveLocation> locations;
            check(carryover_read_save_locations(m, "insaniquarium", libraryId, locations, error) && locations.size() == 2 && locations[1].include.size() == 2 && locations[1].here == r.suggestions[0].folder, "with its folder here and its filters");
            m.revision++; clock.time += 5;
            d.settle(); d.wait(2000);
            std::string up;
            check(saved_in_cloud(cloud, "games/" + libraryId + "/current/tanks/a.tank", up) && !saved_in_cloud(cloud, "games/" + libraryId + "/current/tanks/log.txt", up), "and its files are synced, the others not");
        }
    }

    // ---- leaving the program: at once when nothing is going on, after a question (that starts on "Keep open") while a sync runs ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-h", false);
        d.settle();
        d.set_save("more"); clock.time += 100;
        d.app->model().revision++;
        d.settle();
        d.service.held = true;
        d.app->sync_now();
        d.pump([&]() { return d.app->busy(); }, 2000);
        for (int i = 0; i < 20; ++i) { d.app->update(0.016f); }
        check(d.app->busy(), "(setup) a sync is waiting for the connection");
        d.press(Key::Menu);
        check(!d.app->wants_quit() && d.app->screen_title() == "Close GameSaveSync?", "while a sync runs it asks: " + d.app->screen_title());
        d.press(Key::Menu);
        check(!d.app->wants_quit() && d.app->screen_depth() == 2, "once");
        d.press(Key::Accept);
        check(!d.app->wants_quit() && d.app->screen_depth() == 1, "it starts on Keep open");
        d.press(Key::Menu); d.press(Key::Right); d.press(Key::Accept);
        check(d.app->wants_quit(), "Close anyway closes");
        d.service.held = false;
        d.settle();
        d.app->model().quit = false;
        d.wait(500);
        d.press(Key::Menu);
        check(d.app->wants_quit(), "with nothing going on it closes at once");
    }

    // ---- a homebrew program's shortcut on a console: its saves are in a folder, the game is named from the library, and the shortcut is how it starts ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        cloud.put("/cloud", "library.json", R"LIB({"version":2,"games":[
          {"id":"c1","name":"Celeste","storeAppId":"504230","slots":[{"key":"saves","label":"Saves"}],
           "devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/c"}}}}],"devices":{"pc-1":{"name":"Desktop","platform":"linux"}}})LIB");
        const char *unrelated = R"RCP({"schema":1,"id":"hollow-knight","name":"Hollow Knight","locations":[{"id":"hk","platform":"test","app":"HK","paths":["/hk"],"include":["*.dat"]}]})RCP";
        Device sw(cloud, clock, "Switch", "dev-s", true, true, unrelated, false, false);
        sw.plat.list_titles = [](std::vector<TitleInfo> &out, std::string &)
        {
            out = {{"01006F8002326000", "Animal Crossing: New Horizons"}, {"0500ABCDEF012345", "Celeste"}};
            return true;
        };
        sw.kill(); sw.start();
        sw.settle();
        sw.press(Key::Accept);                                   // "Add your first game"
        sw.wait(2500);                   // the shared library is read
        sw.press(Key::Accept);                                   // the first door: "From the Switch menu"
        sw.pump([&]() { return sw.app->screen_depth() == 3; }, 3000);
        check(sw.app->screen_depth() == 3, "the Switch menu door lists the titles");
        sw.press(Key::Down); sw.press(Key::Accept);              // games first (Animal Crossing), then the shortcut: Celeste
        sw.wait(600);
        check(sw.app->screen_depth() == 3, "then it asks where its saves are");
        sw.press(Key::Accept);                                   // a shortcut's answer is preselected: "A folder on the SD card"
        sw.wait(600);
        check(sw.app->screen_depth() == 3, "then which game it is");
        sw.press(Key::Accept);                                   // the first: Celeste from the shared library (same name as the shortcut)
        sw.wait(800);
        std::string made;
        gss::Json recipe;
        check(sw.disk.read("/data/recipes", "celeste.json", made) && gss::Json::parse(made, recipe), "a recipe was made for the program");
        const gss::Json &loc = recipe.get("locations").items().empty() ? recipe : recipe.get("locations").items()[0];
        check(loc.get("group").str() == "pc", "its save is the PC game's");
        std::string cfgText;
        gss::Json cfg;
        sw.disk.read("/data", "config.json", cfgText);
        gss::Json::parse(cfgText, cfg);
        check(cfg.get("games").get("celeste").get("launch").get("exe").str() == "switch:0500ABCDEF012345", "the chosen shortcut is how it is started on this device: " + cfg.get("games").get("celeste").get("launch").get("exe").str());
        Model fresh(sw.plat);
        fresh.load();
        const GameEntry *celeste = fresh.find("celeste");
        check(celeste && celeste->location && celeste->location->launch.exe == "switch:0500ABCDEF012345", "and the game's launch is that, whatever the recipe says");
        std::string link;
        sw.disk.read("/data", "carryover.json", link);
        check(link.find("c1") != std::string::npos, "and it is linked to exactly that game in the library");
        check(sw.app->screen_depth() == 3, "then it asks where the program's saves are");
        // This route has a second Add screen on top of the first. Finishing must leave both: only the message stays, over the main screen.
        sw.press(Key::Accept);                                   // the first row (a suggestion, or "Choose another folder")
        sw.wait(400);
        if (sw.app->screen_depth() == 4) { sw.press(Key::Accept); sw.wait(400); }   // it was the folder browser: "Choose this folder"
        sw.press(Key::Right); sw.press(Key::Accept);             // "Add game"
        sw.wait(800);
        std::string afterText;
        gss::Json after;
        sw.disk.read("/data", "config.json", afterText);
        gss::Json::parse(afterText, after);
        check(!after.get("games").get("celeste").get("root").str().empty(), "(setup) the game was added");
        check(sw.app->screen_depth() == 2, "after adding, only the message is over the main screen, not an Add screen: " + std::to_string(sw.app->screen_depth()));
        sw.press(Key::Accept);                                   // "OK"
        sw.wait(400);
        check(sw.app->screen_depth() == 1, "and then it is the main screen: " + std::to_string(sw.app->screen_depth()));
    }

    // ---- a homebrew program file on the SD card: found by its .nro, named from the file, started by its path ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device sw(cloud, clock, "Switch", "dev-s", true, true, "{}", false, false);
        sw.plat.list_titles = [](std::vector<TitleInfo> &out, std::string &) { out = {}; return true; };
        sw.disk.put("/switch/some_port", "some_port.nro", "NRO");
        sw.disk.put("/switch/some_port", "readme.txt", "text");
        sw.disk.put("/switch/some_port/Data", "level1.bin", "x");   // a folder, with a capital: the program file is still listed before it, and the cursor starts on the program
        sw.disk.put("/switch/some_port/assets", "a.bin", "x");
        sw.plat.save_search_roots = {"/switch/some_port"};
        sw.kill(); sw.start();
        sw.settle();
        sw.press(Key::Accept);                                   // "Add your first game"
        sw.wait(2500);
        sw.press(Key::Down); sw.press(Key::Accept);              // the second door: "A homebrew program"
        sw.wait(400);
        check(sw.app->screen_depth() == 3, "the homebrew door opens a file picker");
        sw.press(Key::Accept);                                   // the cursor starts on some_port.nro, listed before the folders (readme.txt is not listed)
        sw.wait(600);
        check(sw.app->screen_depth() == 3, "choosing the program asks which game it is");
        sw.press(Key::Accept);                                   // named after the file: "Some Port"
        sw.wait(800);
        Model fresh(sw.plat);
        fresh.load();
        const GameEntry *port = fresh.find("some-port");
        check(port != nullptr, "the program was named after its file and has a recipe");
        check(port && port->location && port->location->launch.exe == "/switch/some_port/some_port.nro", "the program file is how the game starts on this device");
        check(sw.app->screen_depth() == 3, "then it asks where the program's saves are");
    }

    // ---- a game already added, with no way to start it: "How it starts" in its More menu sets one (and Play appears) ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        std::string recipe = RECIPE_NO_LAUNCH;
        for (size_t at = recipe.find("\"test\""); at != std::string::npos; at = recipe.find("\"test\"", at)) { recipe.replace(at, 6, "\"switch\""); }
        Device sw(cloud, clock, "Switch", "dev-s", true, true, recipe.c_str());
        sw.plat.id = "switch";
        sw.plat.list_titles = [](std::vector<TitleInfo> &out, std::string &) { out = {}; return true; };
        sw.disk.put("/switch/insaniquarium", "insaniquarium.nro", "NRO");
        sw.plat.browse_root = "/switch/insaniquarium";
        sw.kill(); sw.start();
        sw.settle();
        {
            Model before(sw.plat);
            before.load();
            const GameEntry *g = before.find("insaniquarium");
            check(g && g->added && g->location && g->location->launch.empty(), "(setup) the game is added and has no way to start");
            check(g && !play_can_launch(before, *g), "(setup) so Play is not offered");
        }
        sw.press(Key::Accept);                                   // its page
        sw.wait(400);
        sw.press(Key::Down); sw.press(Key::Right); sw.press(Key::Accept);   // the buttons: Sync now, Edit, More
        sw.wait(300);
        check(sw.app->screen_depth() == 3, "Edit opens its page");
        sw.press(Key::Down); sw.press(Key::Down);                // past "Name" and the "Launch on this device" heading
        sw.press(Key::Accept);                                   // Executable
        sw.wait(400);
        check(sw.app->screen_depth() == 4, "Executable asks what kind of thing starts the game (on a Switch)");
        sw.press(Key::Accept);                                   // "A homebrew program (.nro file)"
        sw.wait(400);
        check(sw.app->screen_depth() == 4, "which opens a file picker");
        sw.press(Key::Down); sw.press(Key::Accept);              // past "up one level": insaniquarium.nro
        sw.wait(800);
        Model after(sw.plat);
        after.load();
        const GameEntry *g2 = after.find("insaniquarium");
        check(g2 && g2->location && g2->location->launch.exe == "/switch/insaniquarium/insaniquarium.nro", "the program is now how the game starts on this device: " + (g2 && g2->location ? g2->location->launch.exe : std::string("(none)")));
        check(g2 && play_can_launch(after, *g2), "and Play is offered");
        check(sw.app->screen_depth() == 3, "back on the Edit page");
        sw.press(Key::Down);                                     // Arguments
        sw.press(Key::Accept);
        sw.wait(300);
        check(sw.app->screen_depth() == 4, "Arguments asks for text");
        for (const char c : std::string("-windowed")) { sw.app->handle(Event::text(static_cast<uint32_t>(c))); }
        sw.press(Key::Accept);                                   // done typing
        sw.wait(500);
        Model withArgs(sw.plat);
        withArgs.load();
        const GameEntry *g3 = withArgs.find("insaniquarium");
        check(g3 && g3->location && g3->location->launch.args == "-windowed" && g3->location->launch.exe == "/switch/insaniquarium/insaniquarium.nro", "the arguments are kept with the program: " + (g3 && g3->location ? g3->location->launch.args : std::string("(none)")));
        // environment variables: add one (a name, then a value), see it kept with the rest, change it, remove it
        sw.press(Key::Down); sw.press(Key::Down); sw.press(Key::Down); sw.press(Key::Down);   // Working directory, Wait for process, the heading, Add a variable
        sw.press(Key::Accept);
        sw.wait(300);
        check(sw.app->screen_depth() == 4, "a new variable asks for its name");
        for (const char c : std::string("SDL_VIDEODRIVER")) { sw.app->handle(Event::text(static_cast<uint32_t>(c))); }
        sw.press(Key::Accept);
        sw.wait(500);
        check(sw.app->screen_depth() == 4, "then for its value");
        for (const char c : std::string("x11")) { sw.app->handle(Event::text(static_cast<uint32_t>(c))); }
        sw.press(Key::Accept);
        sw.wait(500);
        {
            Model withEnv(sw.plat);
            withEnv.load();
            const GameEntry *ge = withEnv.find("insaniquarium");
            check(ge && ge->location && ge->location->launch.env.count("SDL_VIDEODRIVER") == 1 && ge->location->launch.env.at("SDL_VIDEODRIVER") == "x11", "the variable is kept");
            check(ge && ge->location && ge->location->launch.args == "-windowed" && ge->location->launch.exe == "/switch/insaniquarium/insaniquarium.nro", "with the rest of how the game starts");
        }
        check(sw.app->screen_depth() == 3, "back on the Edit page after adding a variable");
        // the cursor is where "Add a variable" was, which is now the variable itself
        sw.press(Key::Accept);
        sw.wait(300);
        sw.press(Key::Down); sw.press(Key::Accept);              // "Remove it"
        sw.wait(500);
        {
            Model noEnv(sw.plat);
            noEnv.load();
            const GameEntry *ge = noEnv.find("insaniquarium");
            check(ge && ge->location && ge->location->launch.env.empty() && ge->location->launch.args == "-windowed", "removing it leaves the other fields");
        }
        // ... and a retail game or a HOME-menu shortcut is started by the console, by its title id
        sw.plat.list_titles = [](std::vector<TitleInfo> &out, std::string &) { out = {{"0100ABCD00000000", "Some Shop Game"}, {"0500000000000001", "Some Shortcut"}}; return true; };
        sw.kill(); sw.start();
        sw.settle();
        sw.press(Key::Accept);                                   // its page
        sw.wait(400);
        sw.press(Key::Down); sw.press(Key::Right); sw.press(Key::Right); sw.press(Key::Accept);   // the buttons are now Play, Sync now, Edit
        sw.wait(300);
        sw.press(Key::Down); sw.press(Key::Down); sw.press(Key::Accept);   // past "Name" and the heading: Executable
        sw.wait(300);
        sw.press(Key::Down); sw.press(Key::Accept);              // "A game or shortcut on the console"
        sw.pump([&]() { return sw.app->screen_depth() == 4; }, 3000);
        sw.wait(1500);                                           // the console is asked; the list replaces the waiting screen
        check(sw.app->screen_depth() == 4, "the console's games are offered: depth " + std::to_string(sw.app->screen_depth()));
        sw.press(Key::Accept);                                   // the first: the game (shortcuts come after the games)
        sw.wait(800);
        Model viaTitle(sw.plat);
        viaTitle.load();
        const GameEntry *g4 = viaTitle.find("insaniquarium");
        check(g4 && g4->location && g4->location->launch.exe == "switch:0100ABCD00000000", "a console game starts by its title id: " + (g4 && g4->location ? g4->location->launch.exe : std::string("(none)")));
        check(g4 && g4->location && g4->location->launch.args == "-windowed", "the other launch fields stay");
        check(sw.app->screen_depth() == 3, "and it is back on the Edit page");
        std::string library;
        cloud.read("/cloud", "library.json", library);
        check(library.find("-windowed") != std::string::npos && library.find("switch:0100ABCD00000000") != std::string::npos, "and the shared library says how this device starts the game");
    }

    // ---- a handheld: the same three doors; a port is found by its launch script and started through the frontend's launcher ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device hh(cloud, clock, "Handheld", "dev-h", true, false, "{}", false, false);
        hh.plat.port_script_dirs = {"/ports"};
        hh.plat.port_launcher = "/pm/launch.sh";
        hh.plat.emulator_launcher_dirs = {"/emus"};
        hh.plat.rom_saves_dir = "/rom-saves";
        hh.plat.emulator_prefix = "NextUI";
        hh.disk.put("/ports", "Cool Port.sh", "#!/bin/sh");
        hh.disk.put("/ports", "0) Portmaster.sh", "#!/bin/sh");
        hh.disk.put("/ports", "GameSaveSync.sh", "#!/bin/sh");
        hh.disk.put("/ports", "notes.txt", "text");
        hh.disk.put("/mnt/SDCARD/Roms/Game Boy Advance (GBA)", "Cool Game (USA).gba", "ROM");
        hh.disk.put("/emus/GBA.pak", "launch.sh", "#!/bin/sh");
        hh.kill(); hh.start();
        hh.settle();
        hh.press(Key::Accept);                                   // "Add your first game"
        hh.wait(2500);
        check(hh.app->screen_depth() == 2, "(setup) the Add screen is open on a handheld");
        hh.press(Key::Accept);                                   // "A port from PortMaster"
        hh.wait(400);
        check(hh.app->screen_depth() == 3, "the ports door lists the launch scripts (not PortMaster's own, not this app's, not other files)");
        hh.press(Key::Accept);                                   // "Cool Port"
        hh.wait(400);
        check(hh.app->screen_depth() == 3, "then it asks which game it is");
        hh.press(Key::Accept);                                   // named after its script
        hh.wait(800);
        Model fresh(hh.plat);
        fresh.load();
        const GameEntry *port = fresh.find("cool-port");
        check(port && port->location && port->location->launch.exe == "/pm/launch.sh" && port->location->launch.args == "\"/ports/Cool Port.sh\"", "the port is started by the frontend's launcher with its script");
        check(port && port->location && port->location->processes.size() == 1 && port->location->processes[0] == "cmdline:ports/Cool Port.sh", "and the background program knows it is running by its command line");
        check(hh.app->screen_depth() == 3, "then it asks where the port's saves are");
        // a game file: the system, the launcher and the save folder come from where the file is
        while (hh.app->screen_depth() > 1) { hh.press(Key::Back); }
        hh.press(Key::Accept);                                   // "Add your first game" (the port was not added: only its start was set)
        hh.wait(1500);
        hh.press(Key::Down); hh.press(Key::Down); hh.press(Key::Accept);   // the third door: "A game file in an emulator"
        hh.wait(400);
        check(hh.app->screen_depth() == 3, "the game file door opens a file picker");
        hh.press(Key::Accept);                                   // the system folder "Game Boy Advance (GBA)"
        hh.wait(300);
        hh.press(Key::Down); hh.press(Key::Accept);              // past "up one level": the game file
        hh.wait(500);
        check(hh.app->screen_depth() == 3, "choosing the game file asks its name (the system and launcher are worked out)");
    }

    // ---- covers: found once, kept on the device, never needed twice ----
    if (part())
    {
        struct PicHttp : gss::Http
        {
            std::map<std::string, std::string> bodies;
            std::vector<std::string> asked;
            gss::HttpResponse perform(const gss::HttpRequest &request) override
            {
                asked.push_back(request.url);
                gss::HttpResponse out;
                const auto it = bodies.find(request.url);
                if (it != bodies.end()) { out.status = 200; out.body = it->second; } else { out.status = 404; }
                return out;
            }
        };
        const std::string png(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len), jpg(reinterpret_cast<const char *>(kJpg120x56), kJpg120x56_len);
        const std::string base = "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/";
        MemoryFiles disk;
        PicHttp http;
        CoverSource source;
        source.game_id = "some-game"; source.name = "Some Game"; source.steam_id = "777"; source.data_dir = "/data";
        Image image;
        bool fetched = false;
        http.bodies[base + "777/library_600x900.jpg"] = png;
        check(load_cover(source, disk, &http, image, fetched) && fetched && image.w == 60 && image.h == 90, "a poster is fetched from the store art of the game's Steam id");
        check(http.asked.size() == 1, "with one request");
        std::string kept;
        check(disk.read("/data", "covers/some-game.img", kept) && kept == png, "and kept on the device");
        http.asked.clear();
        Image again;
        check(load_cover(source, disk, nullptr, again, fetched) && !fetched && again.w == 60, "the kept copy is used next time, with no network at all");
        check(load_cover(source, disk, &http, again, fetched) && http.asked.empty(), "and with a network it is not asked either");

        // an older game: no tall poster, only the wide header
        MemoryFiles disk2;
        PicHttp http2;
        http2.bodies[base + "777/header.jpg"] = jpg;
        check(load_cover(source, disk2, &http2, image, fetched) && image.w == 120 && image.h == 56, "an older game falls back to the wide store header");
        check(http2.asked.size() == 2 && http2.asked[0].find("library_600x900") != std::string::npos, "after asking for the poster first");

        // nothing found, nothing kept
        MemoryFiles disk3;
        PicHttp http3;
        check(!load_cover(source, disk3, &http3, image, fetched), "a game the store has no art for has none");
        std::string none;
        check(!disk3.read("/data", "covers/some-game.img", none), "and nothing is kept");
        http3.bodies[base + "777/library_600x900.jpg"] = "<html>not a picture</html>";
        check(!load_cover(source, disk3, &http3, image, fetched) && !disk3.read("/data", "covers/some-game.img", none), "a reply that is not a picture is not kept");

        // no Steam id: the game database may know the game by name; otherwise nothing is asked
        MemoryFiles disk4;
        PicHttp http4;
        CoverSource unknown = source;
        unknown.steam_id.clear(); unknown.game_id = "other";
        check(!load_cover(unknown, disk4, &http4, image, fetched) && http4.asked.empty(), "a game with no Steam id and no database asks nobody");
        disk4.put("/gamedb", "games.tsv", "# gss-gamedb 1\nSome Game\t999\t\n");
        unknown.gamedb_root = "/gamedb";
        http4.bodies[base + "999/library_600x900.jpg"] = png;
        check(load_cover(unknown, disk4, &http4, image, fetched) && fetched, "the game database gives the Steam id by the game's name");
        CoverSource odd = source;
        odd.steam_id = "12/../x"; odd.game_id = "odd";
        MemoryFiles disk5;
        PicHttp http5;
        check(!load_cover(odd, disk5, &http5, image, fetched) && http5.asked.empty(), "a Steam id that is not a number is never put in a web address");
        CoverSource slashes = source;
        slashes.game_id = "../../etc/x"; slashes.steam_id = "777";
        http5.bodies[base + "777/library_600x900.jpg"] = png;
        check(load_cover(slashes, disk5, &http5, image, fetched), "a game id with slashes still works");
        std::vector<gss::FileEntry> kept5;
        disk5.list("/data/covers", kept5);
        check(kept5.size() == 1 && kept5[0].path.find('/') == std::string::npos && kept5[0].path.find("..") == std::string::npos, "and its file stays inside the covers folder: " + (kept5.empty() ? std::string("none") : kept5[0].path));
    }

    // ---- the folder pickers only offer places this device has (a missing one just says it cannot be opened) ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device hh(cloud, clock, "Handheld", "dev-h", true, false, "{}", false, false);
        hh.plat.browse_shortcuts = {"/userdata", "/ports", "/roms"};
        hh.disk.put("/ports", "x.sh", "#!");
        Model model(hh.plat);
        model.load();
        const std::vector<std::string> places = browse_places(model);
        check(places.size() == 1 && places[0] == "/ports", "only the shortcuts that exist are offered: " + std::to_string(places.size()));
    }

    // ---- cloud backups follow Carryover's own setting in its layout; a game not looked at yet says "Checking", never "never synced" ----
    if (part())
    {
        struct RetService : Service
        {
            using Service::Service;
            int value{-1};
            int shared_backup_retention() override { return value; }
        };
        MemoryFiles disk, cloud; gss::FakeClock clock; gss::ZlibCodec codec;
        RetService svc(cloud);
        Platform plat;
        plat.id = "test"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &svc;
        disk.put("/data", "config.json", R"({"carryover":true,"device_id":"x"})");
        Model m(plat);
        m.load();
        check(m.keep() == 0, "in Carryover's layout, with nothing said, no cloud backups are made (its default)");
        svc.value = 3;
        check(m.keep() == 3, "and Carryover's setting is followed when its file says one");
        disk.put("/data", "config.json", R"({"carryover":true,"device_id":"x","keep":2})");
        m.refresh_config();
        check(m.keep() == 2, "a choice made on the device wins");
        check(m.safety_copies() == 5 && m.settings().safety_copies == 5, "the copies of this device's saves default to 5 in Carryover's layout, as in Carryover 0.8.2");
        disk.put("/data", "config.json", R"({"carryover":true,"device_id":"x","safety_copies":12})");
        m.refresh_config();
        check(m.safety_copies() == 12 && m.settings().safety_copies == 12, "and the player's number is used");
        disk.put("/data", "config.json", R"({"carryover":true,"device_id":"x","safety_copies":900})");
        m.refresh_config();
        check(m.safety_copies() == 100, "within 1 to 100");
        disk.put("/data", "config.json", R"({"carryover":false})");
        m.refresh_config();
        check(m.keep() == 5, "the older layout keeps its own default");
        check(status_badge(StatusKind::Unknown).text == "Checking" && status_badge(StatusKind::InSync).text == "Synced" && status_badge(StatusKind::Conflict).text == "Conflict", "a game not looked at yet is \"Checking\", not \"Not synced\"");
        check(!needs_attention(StatusKind::Unknown) && needs_attention(StatusKind::Conflict) && needs_attention(StatusKind::Error), "and it does not count as needing attention");
    }

    // ---- the pieces of the homebrew and ROM doors ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device sw(cloud, clock, "Switch", "dev-s", true, true, "{}", false, false);
        check(name_from_file("/switch/some_port/some_port.nro") == "Some Port", "a lower-case program file is named with capitals: " + name_from_file("/switch/some_port/some_port.nro"));
        check(name_from_file("sdmc:/roms/Super Game (USA) [!].gba") == "Super Game", "a game file's tags in brackets are not part of its name: " + name_from_file("sdmc:/roms/Super Game (USA) [!].gba"));
        Model model(sw.plat);
        model.load();
        std::string error;
        const std::string id = recipe_for_rom(model, "Super Game", "sdmc:/roms/Super Game (USA) [!].gba", "RetroArch", {"/ra/saves"}, error);
        check(id == "super-game", "a game file gets a recipe: " + error);
        const GameEntry *g = model.find(id);
        check(g && g->location && g->location->group == "emulation" && g->location->emulator == "RetroArch", "kept as that emulator's save");
        check(g && g->location && g->location->paths.size() == 1 && g->location->paths[0] == "/ra/saves", "the emulator's likely save folder is offered");
        check(g && g->location && g->location->include.size() == 1 && g->location->include[0] == "Super Game (USA) [!].*", "only this game's files in the emulator's shared save folder");
        gss::carryover::LaunchConfig launch;
        launch.exe = "sdmc:/retroarch/retroarch.nro"; launch.args = "{rom}"; launch.rom = "sdmc:/roms/Super Game (USA) [!].gba";
        check(set_recipe_launch(model, id, launch, error), "how the emulator starts it is kept for this device: " + error);
        const GameEntry *again = model.find(id);
        check(again && again->location && again->location->launch.exe == launch.exe && again->location->launch.rom == launch.rom, "and survives reading the recipes again");
        // a shipped recipe (no file of ours) takes the device's own launch too
        model.set_root(id, "rom-test", "/saves");
        const GameEntry *added = model.find(id);
        check(added && added->added && added->location && added->location->launch.exe == launch.exe, "and choosing the save folder afterwards keeps it");
    }

    // ---- a homebrew port on the Switch, started through its HOME-menu shortcut (a forwarder is a title of its own) ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *port = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
            {"id":"mac-portable","platform":"test","app":"A port","paths":["/saves"],"include":["*.dat"],
             "launch":{"exe":"switch:0100ABCDEF012000"}}]})RCP";
        Device a(cloud, clock, "Switch", "dev-s", true, true, port);
        a.title = "0100abcdef012000";
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        check(a.starts == 1 && a.spec.switch_title() == "0100ABCDEF012000", "the forwarder is started by its title id: " + a.spec.exe);
        check(a.marker() && lock_exists(cloud), "session marker and cloud lock");
        a.kill();                                                    // the app ended so the console could start the title
        a.titleRunning = true;
        a.set_save("port progress");
        a.start();                                                   // the background program, running at the menu
        for (int i = 0; i < 40; ++i) { clock.time += 10; if (a.wait(20) && i >= 1) { break; } }
        check(a.marker() && lock_exists(cloud), "while the forwarder runs the session goes on");
        check(cloud_save(cloud) != "port progress", "and the saves are left alone until the program closes");
        a.titleRunning = false;                                      // the program quit and the forwarder with it
        for (int i = 0; i < 40 && a.marker(); ++i) { clock.time += 5; a.pump([&]() { return !a.marker(); }, 100); }
        a.pump([&]() { return !a.marker(); }, 8000);
        check(!a.marker() && !lock_exists(cloud), "when it closes the session ends: lock released, marker cleared");
        check(cloud_save(cloud) == "port progress", "and the save is uploaded");
    }

    // ---- a system that starts the game itself (the Switch): the program does not wait ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Switch", "dev-s", true, true);
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        check(a.starts == 1 && a.marker(), "started, marker written");
        std::string text;
        a.disk.read("/data", "play-insaniquarium.json", text);
        check(text.find("\"detached\":true") != std::string::npos, "the marker says nobody here waits for the game");
        a.kill();
        a.processRunning = true;               // the title is running: the background program sees it
        a.set_save("played on the switch");
        a.start();
        clock.time += 300;
        a.wait(800);
        check(a.marker(), "while the title runs the session stays");
        a.processRunning = false;
        for (int i = 0; i < 40 && a.marker(); ++i) { clock.time += 5; a.pump([&]() { return !a.marker(); }, 100); }
        a.pump([&]() { return !a.marker(); }, 8000);
        check(cloud_save(cloud) == "played on the switch" && !lock_exists(cloud), "when the title closes the background program uploads and releases");
    }

    // ---- the console starts the app again when the game closes: the session is finished on its own screen, as when the app waited, not quietly behind the home screen ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Switch", "dev-s", true, true);
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.kill();                                                    // the app ended so the console could start the game
        a.set_save("played, then the console brought the app back");
        clock.time += 1200;                                          // the game was played and has closed (nothing runs)
        a.running = false;
        a.start();
        check(a.app->screen_depth() == 2, "the app comes back on the play screen, over the home screen");
        a.pump([&]() { return !a.marker(); }, 8000);
        check(!a.marker() && !lock_exists(cloud), "the session is finished: marker cleared, lock released");
        check(cloud_save(cloud) == "played, then the console brought the app back", "and the save is uploaded");
        a.wait(600);
        check(a.app->screen_depth() == 2, "the screen stays to say how it went");
        a.press(Key::Accept); a.wait(300);
        check(a.app->screen_depth() == 1, "and leaves to the home screen");
        a.kill(); a.start();
        check(a.app->screen_depth() == 1, "with no session open the app starts on the home screen as before");
    }

    // ---- a homebrew program started from the app by its file (reVC): no title of its own, so the session lasts while the loader's title is up, not 90 s ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *port = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
            {"id":"mac-portable","platform":"test","app":"A port","paths":["/saves"],"include":["*.dat"],
             "launch":{"exe":"/switch/port/port.nro"}}]})RCP";
        Device a(cloud, clock, "Switch", "dev-s", true, true, port);
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        check(a.starts == 1 && a.marker(), "the program is started and the session marker written");
        a.kill();                                                    // the app ended so the loader could run the program
        a.processRunning = true;                                     // the loader's title is up: the program is running
        a.set_save("saved while playing");
        a.start();                                                   // the background program, at the menu
        for (int i = 0; i < 30; ++i) { clock.time += 30; a.wait(40); }   // 15 minutes of play: far longer than the 90 s grace time
        check(a.marker() && lock_exists(cloud), "while the program runs its session goes on, long after the grace time");
        check(cloud_save(cloud) != "saved while playing", "and the saves are not uploaded mid-game");
        a.kill();                                                    // the player quit the program: the console starts the app again
        a.processRunning = false; a.running = false;
        a.start();
        check(a.app->screen_depth() == 2, "the app comes back on the play screen");
        a.pump([&]() { return !a.marker(); }, 8000);
        check(!a.marker() && !lock_exists(cloud) && cloud_save(cloud) == "saved while playing", "which uploads the save once, and releases the game");
    }

    // ---- the same program closed from the HOME menu ("close software"): the title is gone and the app is never brought back; the background program finishes the session ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        const char *port = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
            {"id":"mac-portable","platform":"test","app":"A port","paths":["/saves"],"include":["*.dat"],
             "launch":{"exe":"/switch/port/port.nro"}}]})RCP";
        Device a(cloud, clock, "Switch", "dev-s", true, true, port);
        a.plat.watch_games = true;
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.kill();
        a.processRunning = true;                                     // the program runs under the loader's title
        a.set_save("played, then closed from the HOME menu");
        a.start();                                                   // the background program, at the menu
        for (int i = 0; i < 10; ++i) { clock.time += 30; a.wait(40); }
        check(a.marker() && cloud_save(cloud) != "played, then closed from the HOME menu", "while it runs the session goes on and nothing is uploaded");
        a.processRunning = false;                                    // closed from the HOME menu: the title is gone, nothing starts the app again
        for (int i = 0; i < 12 && a.marker(); ++i) { clock.time += 4; a.pump([&]() { return !a.marker(); }, 100); }
        a.pump([&]() { return !a.marker(); }, 8000);
        check(!a.marker() && !lock_exists(cloud), "when the title is gone the session ends within seconds: marker cleared, lock released");
        check(cloud_save(cloud) == "played, then closed from the HOME menu", "and the save is uploaded");
        check(a.app->screen_depth() == 1, "without any screen opening");
    }

    // ---- a SHORT session on the Switch: the game closes long before the 90 s grace time is over; the upload must not wait for it ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Switch", "dev-s", true, true);
        a.plat.watch_games = true;                                   // the Switch's background program watches the running titles
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.kill();                                                    // the app ended so the console could start the title
        a.processRunning = true;                                     // the title is running: the background program sees it
        a.set_save("a short game");
        a.start();
        clock.time += 12; a.wait(600);
        check(a.marker() && cloud_save(cloud) != "a short game", "while the short game runs the session stays and its save is left alone");
        a.processRunning = false;                                    // the player quit 12 s after the game started
        for (int i = 0; i < 8 && a.marker(); ++i) { clock.time += 4; a.pump([&]() { return !a.marker(); }, 100); }   // 32 s at most: well inside the 90 s grace
        a.pump([&]() { return !a.marker(); }, 8000);
        check(!a.marker() && !lock_exists(cloud), "when the short game closes the session ends within seconds, not after the grace time");
        check(cloud_save(cloud) == "a short game", "and its save is uploaded");
    }

    // ---- a game started outside the app (the system's menu, a shortcut): the background program watches ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a", false);
        std::vector<bool> awake;
        std::vector<std::string> notes;
        a.plat.watch_games = true;
        a.plat.keep_awake = [&](bool on) { awake.push_back(on); };
        a.plat.notify = [&](const std::string &title, const std::string &body) { notes.push_back(title + ": " + body); };
        a.kill(); a.start();
        a.settle();                                          // first sync: the game is in the shared library, the cloud has this device's save
        check(!a.marker() && !lock_exists(cloud), "no session while nothing runs");
        a.processRunning = true;                             // the player started the game from the menu
        clock.time += 5;
        a.pump([&]() { return a.marker() && lock_exists(cloud); }, 4000);
        std::string text;
        a.disk.read("/data", "play-insaniquarium.json", text);
        std::string who;
        check(a.marker() && text.find("\"watched\":true") != std::string::npos, "a game seen running gets a watched session marker");
        check(lock_exists(cloud, &who) && who == "Handheld", "and the cloud lock is taken, so other devices can see it is being played here");
        a.set_save("played from the menu");
        for (int i = 0; i < 20; ++i) { clock.time += 10; a.pump([]() { return false; }, 20); }
        check(cloud_save(cloud) != "played from the menu" && a.marker() && lock_exists(cloud), "while it runs its saves are left alone and the lock stays");
        check(awake.empty(), "no reason to hold the device awake while the game runs");
        a.processRunning = false;                            // the player quit
        clock.time += 4;                                     // a few seconds later: the next look at the running programs
        a.pump([&]() { return !a.marker() && !lock_exists(cloud); }, 6000);
        check(cloud_save(cloud) == "played from the menu", "within seconds of the game closing its save is on the cloud");
        check(!a.marker() && !lock_exists(cloud), "the lock is released and the session cleared");
        a.pump([&]() { return awake.size() >= 2; }, 2000);
        check(!awake.empty() && awake.front() && !awake.back(), "the device was asked to stay awake for the upload, and told it could sleep after");
        check(notes.empty(), "nothing needed the player's attention");
    }

    // ---- ... another device already holds the lock: it is left alone, the player is told ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device b(cloud, clock, "Switch", "dev-b", true, true);
        Device a(cloud, clock, "Handheld", "dev-a", false);
        std::vector<std::string> notes;
        a.plat.watch_games = true;
        a.plat.notify = [&](const std::string &title, const std::string &body) { notes.push_back(title + ": " + body); };
        a.kill(); a.start();
        b.settle(); a.settle();
        b.play_from_home(); b.pump([&]() { return b.starts > 0; });
        std::string who;
        check(lock_exists(cloud, &who) && who == "Switch", "the Switch is being played");
        a.processRunning = true;                             // and the handheld starts the same game
        clock.time += 5;
        a.pump([&]() { return !notes.empty(); }, 4000);
        check(lock_exists(cloud, &who) && who == "Switch", "the handheld did not take the Switch's lock over");
        check(!notes.empty() && notes[0].find("Switch") != std::string::npos, "the player is told it is also being played on the Switch");
        a.processRunning = false;
        clock.time += 4;
        a.pump([&]() { return !a.marker(); }, 6000);
        check(lock_exists(cloud, &who) && who == "Switch", "when the handheld's game closes the Switch's lock is still there");
    }

    // ---- ... no connection at the start or at the end ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a", false);
        a.plat.watch_games = true;
        a.kill(); a.start();
        a.settle();
        a.service.down = true;
        a.processRunning = true;
        clock.time += 5;
        a.pump([&]() { return a.marker(); }, 4000);
        check(a.marker() && !lock_exists(cloud), "offline when the game starts: the session is kept, no lock, the game plays on");
        a.set_save("played offline");
        a.processRunning = false;
        clock.time += 4;
        a.wait(1500);
        check(cloud_save(cloud) != "played offline", "offline at the end: nothing is lost, nothing is uploaded yet");
        a.service.down = false;
        for (int i = 0; i < 30 && cloud_save(cloud) != "played offline"; ++i) { clock.time += 10; a.pump([&]() { return cloud_save(cloud) == "played offline"; }, 200); }
        a.pump([&]() { return !a.marker(); }, 6000);
        check(cloud_save(cloud) == "played offline" && !a.marker(), "the connection is back: it uploads and the session ends");
    }

    // ---- ... the app's own play session is not taken over ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.plat.watch_games = true;
        a.kill(); a.start();
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; });
        a.processRunning = true;
        clock.time += 5;
        a.wait(400);
        std::string text;
        a.disk.read("/data", "play-insaniquarium.json", text);
        check(a.starts == 1 && a.marker() && text.find("\"watched\"") != std::string::npos && text.find("\"watched\":true") == std::string::npos, "a session started from the app stays the app's own (not a watched one)");
    }

    // ---- ... a platform that does not watch behaves as before ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Mac", "dev-m", false);
        a.settle();
        a.processRunning = true;
        clock.time += 10;
        a.wait(400);
        check(!a.marker() && !lock_exists(cloud), "without watch_games nothing is started by a running game");
    }

    // ---- restoring an older save: the game screen offers it, lists Drive's backups, and puts the chosen one back everywhere ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        clock.time = 1795000000;
        Device a(cloud, clock, "Handheld", "dev-a", false), b(cloud, clock, "Switch", "dev-b", false, false, RECIPE, true, false);
        a.settle();
        a.set_save("day 1");
        clock.time += 60; a.app->sync_now(); a.settle();
        check(cloud_save(cloud) == "day 1", "the first save is on the cloud");
        b.app->sync_now(); b.pump([&]() { return b.save() == "day 1"; }, 6000);
        check(b.save() == "day 1", "the other device has day 1");
        clock.time += 100;
        a.set_save("day 2");
        a.app->sync_now(); a.pump([&]() { return cloud_save(cloud) == "day 2"; }, 6000); a.settle();
        check(cloud_save(cloud) == "day 2", "the second save replaced it (and day 1 was backed up)");
        clock.time += 100;
        // home -> the game -> "Restore an older save" (Sync now, Where its saves go, Restore an older save)
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::Accept);
        a.press(Key::Down); a.press(Key::Down);
        a.press(Key::Accept);
        a.wait(1500);
        a.press(Key::Accept);                       // the newest (and only) older save: what to do with it
        a.pump([&]() { return false; }, 200);
        a.press(Key::Accept);                       // "Restore it"
        a.pump([&]() { return false; }, 200);
        a.press(Key::Right); a.press(Key::Accept);  // "Restore" in the question
        a.pump([&]() { return cloud_save(cloud) == "day 1" && a.save() == "day 1"; }, 8000);
        check(cloud_save(cloud) == "day 1", "the chosen older save is the one on the cloud now");
        check(a.save() == "day 1", "and on this device");
        clock.time += 30;
        b.app->sync_now(); b.pump([&]() { return b.save() == "day 2"; }, 3000);   // it never saw day 2 (it was restored before it looked)
        check(b.save() == "day 1", "and the other device is in step with it");
        // "Back up now" (X) on the same list: this device's saves become a pinned backup, and nothing else changes
        auto manual_backups = [&]() { std::lock_guard<std::recursive_mutex> guard(cloud.lock); int n = 0; for (const auto &entry : cloud.data) { if (entry.first.find("_manual.zip") != std::string::npos) { ++n; } } return n; };
        check(manual_backups() == 0, "no backup on request yet");
        a.pump([&]() { return a.app->screen_depth() == 4; }, 5000);   // the "Restored" message
        a.press(Key::Accept);
        a.pump([&]() { return false; }, 1500);      // the list is read again
        a.press(Key::Alt1);
        a.pump([&]() { return manual_backups() == 1; }, 6000);
        check(manual_backups() == 1, "X makes a backup of this device's saves on request");
        check(cloud_save(cloud) == "day 1" && a.save() == "day 1", "which changes neither the cloud's save nor this device's");
        a.pump([&]() { return a.app->screen_depth() == 4; }, 5000);   // the message
        a.press(Key::Accept);
        a.pump([&]() { return false; }, 1500);
        // ... it can be unpinned and deleted from the list (the newest backup is the first row)
        a.press(Key::Accept);                       // the newest backup: its options
        a.pump([&]() { return false; }, 200);
        a.press(Key::Down); a.press(Key::Down); a.press(Key::Accept);   // "Delete it"
        a.pump([&]() { return false; }, 200);
        a.press(Key::Right); a.press(Key::Accept);  // "Delete" in the question
        a.pump([&]() { return manual_backups() == 0; }, 6000);
        check(manual_backups() == 0, "a backup can be deleted from the list");
        // Settings -> Devices (Carryover's Devices page, read only): it opens, reads the shared library, and Back returns
        a.pump([&]() { return a.app->screen_depth() == 4; }, 5000);
        a.press(Key::Accept);                       // the "Deleted" message
        a.pump([&]() { return false; }, 500);
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::PageDown); a.press(Key::PageDown);   // Library, Cloud, Settings
        a.pump([&]() { return false; }, 400);
        a.press(Key::Down); a.press(Key::Down);     // Recent activity, Device name, Devices
        a.press(Key::Accept);
        check(a.app->screen_depth() == 2, "Devices opens from Settings");
        a.pump([&]() { return false; }, 1500);
        a.press(Key::Back);
        check(a.app->screen_depth() == 1, "and Back returns to Settings");
    }

    // ---- the library: search and sort (as in Carryover's library: a search field, and sort by name or by last sync) ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-a", false);
        d.settle();
        // two more games, added here: a name that sorts before and one that sorts after "Insaniquarium Deluxe"
        auto recipe = [&](const std::string &id, const std::string &name)
        {
            d.disk.put("/recipes", id + ".json", "{\"schema\":1,\"id\":\"" + id + "\",\"name\":\"" + name + "\",\"locations\":[{\"id\":\"mac-portable\",\"platform\":\"test\",\"app\":\"X\",\"paths\":[\"/saves-" + id + "\"],\"include\":[\"*.dat\"]}]}");
        };
        recipe("aardvark", "Aardvark Quest"); recipe("zebra", "Zebra Run");
        gss::Json cfg = gss::Json::object(), games = gss::Json::object();
        for (const char *id : {"insaniquarium", "aardvark", "zebra"})
        {
            gss::Json g = gss::Json::object();
            g.set("location", "mac-portable").set("root", std::string("/saves") + (std::string(id) == "insaniquarium" ? "" : std::string("-") + id));
            games.set(id, g);
        }
        cfg.set("games", games).set("device", "Handheld").set("keep", 5).set("carryover", true).set("device_id", "dev-a");
        d.disk.put("/data", "config.json", cfg.dump(true));
        d.kill(); d.start(); d.settle();
        // The first game's name: from the top buttons, down past Search/Sort (and the filters when they show: their first, "All", is harmless to choose) to the first tile
        auto first_game = [&]() -> std::string
        {
            while (d.app->screen_depth() > 1) { d.press(Key::Back); }
            for (int i = 0; i < 6; ++i) { d.press(Key::Up); }
            d.press(Key::Down); d.press(Key::Down);
            d.press(Key::Accept);
            if (d.app->screen_depth() == 1) { d.press(Key::Down); d.press(Key::Accept); }   // that was the filters
            const std::string name = d.app->screen_title();
            while (d.app->screen_depth() > 1) { d.press(Key::Back); }
            return name;
        };
        const std::string byName = first_game();
        check(byName == "Aardvark Quest", "the library is sorted by name: " + byName);
        // the search button is under Sync all / Add game: Up to the buttons, Down to Search
        auto to_search = [&]() { for (int i = 0; i < 6; ++i) { d.press(Key::Up); } d.press(Key::Down); };
        to_search();
        d.press(Key::Accept);                       // the keyboard
        check(d.app->screen_depth() == 2, "Search opens the keyboard");
        for (const char c : std::string("RUN")) { d.app->handle(Event::text(static_cast<uint32_t>(c))); }   // not case sensitive
        d.press(Key::Accept);
        check(d.app->screen_depth() == 1, "and typing is done");
        const std::string found = first_game();
        check(found == "Zebra Run", "a search keeps the games with the words in their name: " + found);
        // X clears it
        to_search();
        d.press(Key::Alt1);
        const std::string cleared = first_game();
        check(cleared == "Aardvark Quest", "X clears the search: " + cleared);
        // a search nothing matches leaves no game to open (Accept lands on "Add game")
        to_search();
        d.press(Key::Accept);
        for (const char c : std::string("qqq")) { d.app->handle(Event::text(static_cast<uint32_t>(c))); }
        d.press(Key::Accept);
        const std::string none = first_game();
        check(none != "Aardvark Quest" && none != "Zebra Run" && none != "Insaniquarium Deluxe", "no match leaves no game to open: " + none);
        to_search(); d.press(Key::Alt1);
        // Sort: it is kept in the settings file
        to_search(); d.press(Key::Right); d.press(Key::Accept);
        check(d.app->screen_depth() == 2, "Sort opens a list");
        d.press(Key::Down); d.press(Key::Accept);   // by last sync
        std::string cfgText;
        d.disk.read("/data", "config.json", cfgText);
        check(cfgText.find("\"library_sort\"") != std::string::npos && cfgText.find("recent") != std::string::npos, "the order is kept in the settings file");
        d.kill(); d.start(); d.settle();
        to_search(); d.press(Key::Right);
        d.press(Key::Accept); d.press(Key::Back);   // the list opens on the kept order and Back leaves it alone
        check(d.app->screen_depth() == 1, "and Back from the sort list changes nothing");
    }

    // ---- Carryover's Trash: a game is deleted from the library on its page, shows up in Settings > Trash, can be restored or deleted for good ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-a", false);
        d.settle();
        for (int i = 0; i < 40 && cloud_key(cloud).empty(); ++i) { clock.time += 10; d.wait(20); }   // the first sync registers the game in the shared library
        auto library = [&]() { std::string text; cloud.read("/cloud", "library.json", text); gss::Json lib; gss::Json::parse(text, lib); return lib; };
        auto game_node = [&]() -> gss::Json { const gss::Json lib = library(); return lib.get("games").items().empty() ? gss::Json::object() : lib.get("games").items()[0]; };
        auto trash_rows = [&]() { int n = 0; const gss::Json lib = library(); for (const gss::Json &g : lib.get("games").items()) { if (g.get("deleted").boolean(false) && !g.get("devices").members().empty()) { ++n; } } return n; };
        check(library().get("games").items().size() == 1 && !game_node().get("deleted").boolean(false), "(setup) the game is in the shared library");
        int tab = 0;                                                 // the section the home screen is on: Library, Cloud, Settings (it stays where it was left)
        auto go_to_tab = [&](int want) { for (int i = 0; i < (want - tab + 3) % 3; ++i) { d.press(Key::PageDown); } tab = want; };
        auto to_trash_page = [&]()
        {
            while (d.app->screen_depth() > 1) { d.press(Key::Back); }
            go_to_tab(2);
            d.pump([&]() { return false; }, 400);
            for (int i = 0; i < 12; ++i) { d.press(Key::Up); }       // the settings list remembers where it was
            d.press(Key::Down); d.press(Key::Down); d.press(Key::Down);   // Recent activity, Device name, Devices, Trash
            d.press(Key::Accept);
            d.pump([&]() { return d.app->screen_title() == "Trash"; }, 2000);
            d.pump([&]() { return false; }, 1500);                  // the library is read
        };
        // Settings > Trash is empty to begin with
        to_trash_page();
        check(d.app->screen_title() == "Trash", "Settings has a Trash page");
        d.press(Key::Accept);                                        // nothing to choose: nothing happens
        check(d.app->screen_depth() == 2, "an empty trash has nothing to open");
        d.press(Key::Back);
        // the game's page -> More -> Delete from library...
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
        go_to_tab(0);                                                // back to the Library tab
        d.pump([&]() { return false; }, 300);
        for (int i = 0; i < 6; ++i) { d.press(Key::Up); }
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);   // the first game (as the search test finds it)
        d.pump([&]() { return false; }, 400);
        if (d.app->screen_depth() < 2) { d.press(Key::Down); d.press(Key::Accept); d.pump([&]() { return false; }, 400); }
        check(d.app->screen_depth() == 2, "(setup) the game's page is open");
        d.press(Key::Down); for (int i = 0; i < 4; ++i) { d.press(Key::Right); }   // the last of the buttons: More
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_depth() == 3, "More opens its list");
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);   // Where its saves go, Stop syncing, Delete from library...
        d.pump([&]() { return false; }, 300);
        d.press(Key::Accept);                                        // Move to the trash (the other choice is deleting it for good, with its cloud saves)
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title() == "Delete game", "Delete from library asks first");
        d.press(Key::Accept);                                        // Cancel
        d.pump([&]() { return false; }, 300);
        check(!game_node().get("deleted").boolean(false), "Cancel deletes nothing");
        // again, and confirm
        d.press(Key::Accept);                                        // More (the cursor is still on it)
        d.pump([&]() { return false; }, 300);
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Accept);                                        // Move to the trash
        d.pump([&]() { return false; }, 300);
        d.press(Key::Right); d.press(Key::Accept);                   // Move to trash
        d.pump([&]() { return game_node().get("deleted").boolean(false); }, 6000);
        check(game_node().get("deleted").boolean(false) && !game_node().get("deletedAt").str().empty(), "the game is in the trash in the shared library");
        check(!game_node().get("devices").members().empty() && !game_node().get("slots").items().empty(), "with its settings kept");
        d.pump([&]() { return d.app->screen_title() == "Moved to the trash"; }, 3000);
        check(d.app->screen_title() == "Moved to the trash", "and the player is told where it went");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 400);
        {
            Model after(d.plat);
            after.load();
            check(after.find("insaniquarium") == nullptr || !after.find("insaniquarium")->added, "it is gone from this device's list");
        }
        // Settings > Trash lists it; Restore brings it back
        to_trash_page();
        d.press(Key::Accept);                                        // the game
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_depth() == 3, "choosing a game in the trash offers Restore and Delete permanently");
        d.press(Key::Accept);                                        // Restore
        d.pump([&]() { return !game_node().get("deleted").boolean(false); }, 6000);
        check(!game_node().get("deleted").boolean(false) && game_node().get("deletedAt").str().empty(), "Restore takes the game out of the trash for every device");
        check(!game_node().get("devices").members().empty(), "with its settings as they were");
        d.pump([&]() { return d.app->screen_title() == "Done"; }, 3000);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 1500);
        check(d.app->screen_title() == "Trash", "and the Trash page is back");
        d.press(Key::Accept);                                        // empty now: nothing to open
        check(d.app->screen_depth() == 2, "now empty");
        // Delete permanently: the library keeps only the name; the cloud's saves stay
        {
            gss::Json lib = library();
            gss::Json node = lib.get("games").items()[0];
            node.set("deleted", true).set("deletedAt", "2026-11-20T10:00:00.000Z");
            gss::Json games = gss::Json::array();
            games.push(node);
            lib.set("games", games);
            cloud.put("/cloud", "library.json", lib.dump(true));
        }
        d.press(Key::Back);
        to_trash_page();
        check(trash_rows() == 1, "(setup) a game deleted on another device is in the trash");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Down); d.press(Key::Accept);                    // Delete permanently...
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title().rfind("Delete ", 0) == 0, "deleting for good asks first");
        d.press(Key::Right); d.press(Key::Accept);
        d.pump([&]() { return trash_rows() == 0; }, 6000);
        check(trash_rows() == 0 && game_node().get("deleted").boolean(false) && game_node().get("devices").members().empty() && game_node().get("slots").items().empty(), "it is a bare tombstone: only its name is left");
        check(!game_node().get("name").str().empty(), "which still has its name");
        // anything in the trash for more than 30 days loses its settings when the page opens
        {
            gss::Json lib = library();
            gss::Json node = lib.get("games").items()[0];
            gss::Json other = node;
            other.set("id", "old-one").set("name", "Old Quest").set("deleted", true).set("deletedAt", "2020-01-01T00:00:00.000Z");
            gss::Json devices = gss::Json::object(), dev = gss::Json::object();
            dev.set("deviceName", "PC");
            devices.set("dev-pc", dev);
            other.set("devices", devices);
            gss::Json games = gss::Json::array();
            games.push(node); games.push(other);
            lib.set("games", games);
            cloud.put("/cloud", "library.json", lib.dump(true));
        }
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
        to_trash_page();
        check(trash_rows() == 0, "a game that has been in the trash for over 30 days is stripped of its settings when the Trash opens");

        // Leftover cloud saves: the folder of the game deleted for good is still on Drive, and is listed
        auto folder_exists = [&](const std::string &key) { std::lock_guard<std::recursive_mutex> guard(cloud.lock); const std::string prefix = "/cloud/games/" + key + "/"; for (const auto &entry : cloud.data) { if (entry.first.compare(0, prefix.size(), prefix) == 0) { return true; } } return false; };
        const std::string gameKey = game_node().get("id").str();
        check(folder_exists(gameKey), "(setup) the deleted game's saves are still on Drive");
        d.press(Key::Accept);                                        // its row under "Leftover cloud saves"
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_depth() == 3, "a leftover offers Restore and Delete");
        d.press(Key::Accept);                                        // Restore
        d.pump([&]() { return !game_node().get("deleted").boolean(false); }, 6000);
        check(!game_node().get("deleted").boolean(false) && !game_node().get("slots").items().empty(), "Restore makes the game again, under its id, with the slots found on Drive");
        check(game_node().get("id").str() == gameKey && folder_exists(gameKey), "and the saves on Drive are untouched");
        d.pump([&]() { return d.app->screen_title() == "Done"; }, 3000);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 1500);
        // Delete permanently, with its cloud saves: from the trash
        {
            gss::Json lib = library();
            gss::Json node = lib.get("games").items()[0];
            node.set("deleted", true).set("deletedAt", "2023-11-10T10:00:00.000Z");
            gss::Json games = gss::Json::array();
            games.push(node);
            lib.set("games", games);
            cloud.put("/cloud", "library.json", lib.dump(true));
        }
        d.press(Key::Back);
        to_trash_page();
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);   // Delete with its cloud saves and backups...
        d.pump([&]() { return false; }, 300);
        d.press(Key::Right); d.press(Key::Accept);
        d.pump([&]() { return !folder_exists(gameKey); }, 6000);
        check(!folder_exists(gameKey), "deleting with its cloud saves removes the game's folder on Drive");
        check(game_node().get("deleted").boolean(false) && game_node().get("devices").members().empty() && !game_node().get("name").str().empty(), "and the game is a bare tombstone");
        d.pump([&]() { return d.app->screen_title() == "Done"; }, 3000);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 1500);
        // a folder no game uses: it can be deleted from the list
        cloud.put("/cloud", "games/stranger/current/saves/x.sav", "x");
        d.press(Key::Back);
        to_trash_page();
        check(d.app->screen_depth() == 2 && folder_exists("stranger"), "(setup) a folder that no game uses is listed");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Down); d.press(Key::Accept);                    // Delete...
        d.pump([&]() { return false; }, 300);
        d.press(Key::Accept);                                        // Cancel
        check(folder_exists("stranger"), "Cancel deletes nothing");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Down); d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Right); d.press(Key::Accept);
        d.pump([&]() { return !folder_exists("stranger"); }, 6000);
        check(!folder_exists("stranger"), "Delete removes its saves and backups from Drive");
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
    }

    // ---- Carryover's Devices page: forget a device, and "This is me" takes over an earlier install's settings ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-a", false);
        d.settle();
        for (int i = 0; i < 40 && cloud_key(cloud).empty(); ++i) { clock.time += 10; d.wait(20); }   // the first sync registers the game in the shared library
        auto library = [&]() { std::string text; cloud.read("/cloud", "library.json", text); gss::Json lib; gss::Json::parse(text, lib); return lib; };
        {
            // other devices appear in the catalog: a PC, an earlier install of this handheld, and another Linux device
            gss::Json lib = library();
            gss::Json games = gss::Json::array();
            gss::Json stardew = lib.get("games").items()[0];
            auto entry = [](const char *name, const char *path, const char *at) { gss::Json e = gss::Json::object(), p = gss::Json::object(); p.set("saves", path); e.set("deviceName", name).set("paths", p).set("launchMode", "direct").set("updatedAt", at); return e; };
            stardew.member("devices").set("pc-1", entry("Desktop", "/pc", "2023-11-10T10:00:00.000Z"));
            stardew.member("devices").set("old-hh", entry("Handheld", "/old", "2023-11-01T10:00:00.000Z"));
            games.push(stardew);
            gss::Json celeste = gss::Json::object(), slots = gss::Json::array(), slot = gss::Json::object(), devices = gss::Json::object();
            slot.set("key", "saves").set("label", "Saves");
            slots.push(slot);
            devices.set("old-hh", entry("Handheld", "/celeste", "2023-11-05T10:00:00.000Z"));
            celeste.set("id", "celeste-1").set("name", "Celeste").set("slots", slots).set("devices", devices).set("createdAt", "2023-10-01T10:00:00.000Z").set("updatedAt", "2023-11-05T10:00:00.000Z");
            games.push(celeste);
            lib.set("games", games);
            auto record = [](const char *name, const char *platform, const char *at) { gss::Json r = gss::Json::object(); r.set("name", name).set("platform", platform).set("updatedAt", at); return r; };
            gss::Json records = lib.get("devices");
            records.set("pc-1", record("Desktop", "windows", "2023-11-10T10:00:00.000Z"));
            records.set("old-hh", record("Handheld", "linux", "2023-11-05T10:00:00.000Z"));
            records.set("deck-1", record("Steam Deck", "linux", "2023-10-01T10:00:00.000Z"));
            lib.set("devices", records);
            cloud.put("/cloud", "library.json", lib.dump(true));
        }
        auto game_devices = [&](const std::string &id) -> gss::Json { const gss::Json lib = library(); for (const gss::Json &g : lib.get("games").items()) { if (g.get("id").str() == id || g.get("name").str() == id) { return g.get("devices"); } } return gss::Json::object(); };
        auto stardew_devices = [&]() { const gss::Json lib = library(); return lib.get("games").items()[0].get("devices"); };
        int tab = 0;
        auto open_devices = [&]()
        {
            while (d.app->screen_depth() > 1) { d.press(Key::Back); }
            for (int i = 0; i < (2 - tab + 3) % 3; ++i) { d.press(Key::PageDown); }
            tab = 2;
            d.pump([&]() { return false; }, 300);
            for (int i = 0; i < 12; ++i) { d.press(Key::Up); }
            d.press(Key::Down); d.press(Key::Down);                  // Recent activity, Device name, Devices
            d.press(Key::Accept);
            d.pump([&]() { return d.app->screen_title() == "Devices"; }, 2000);
            d.pump([&]() { return false; }, 1500);
        };
        open_devices();
        check(d.app->screen_title() == "Devices", "(setup) the Devices page is open");
        // the first other device is the PC (the newest change). It runs on another system: only Forget is offered
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_depth() == 3, "a device can be chosen");
        d.press(Key::Accept);                                        // Forget...
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title() == "Forget device", "forgetting asks first");
        d.press(Key::Accept);                                        // Cancel
        d.pump([&]() { return false; }, 300);
        check(stardew_devices().has("pc-1") && library().get("version").num(2) == 2.0, "Cancel changes nothing");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Right); d.press(Key::Accept);                   // Forget
        d.pump([&]() { return !stardew_devices().has("pc-1"); }, 6000);
        check(!stardew_devices().has("pc-1") && stardew_devices().has("old-hh"), "Forget takes the device's settings out of the library, and only its");
        check(!library().get("devices").get("pc-1").get("forgottenAt").str().empty() && library().get("version").num(2) == 3.0, "its record is marked forgotten and the catalog is version 3");
        d.pump([&]() { return d.app->screen_title() == "Done"; }, 3000);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 1500);
        // the earlier install of this handheld is the first now: "This is me" is offered first
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Accept);                                        // This is me...
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title().rfind("Use the settings of", 0) == 0, "taking over asks first");
        d.press(Key::Right); d.press(Key::Accept);
        d.pump([&]() { return game_devices("Celeste").has("dev-a"); }, 6000);
        check(game_devices("Celeste").has("dev-a") && game_devices("Celeste").get("dev-a").get("paths").get("saves").str() == "/celeste" && !game_devices("Celeste").has("old-hh"), "This is me moves the earlier install's settings to this device");
        check(stardew_devices().has("dev-a") && stardew_devices().get("dev-a").get("paths").get("saves").str() == "/saves" && !stardew_devices().has("old-hh"), "where this device had its own, the newer ones stay");
        check(!library().get("devices").get("old-hh").get("forgottenAt").str().empty(), "and the earlier install is forgotten");
        d.pump([&]() { return d.app->screen_title() == "Done"; }, 3000);
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 1500);
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
    }

    // ---- the Saves card: a game's save locations (names, filters, other devices' folders), and removing one ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-a", false);
        d.settle();
        for (int i = 0; i < 40 && cloud_key(cloud).empty(); ++i) { clock.time += 10; d.wait(20); }   // the first sync registers the game in the shared library
        auto library = [&]() { std::string text; cloud.read("/cloud", "library.json", text); gss::Json lib; gss::Json::parse(text, lib); return lib; };
        {
            // another device keeps the game in two locations: its saves (the one this device syncs) and its mods
            gss::Json lib = library();
            gss::Json game = lib.get("games").items()[0];
            gss::Json slot = gss::Json::object();
            slot.set("key", "mods").set("label", "Mods");
            game.member("slots").push(slot);
            gss::Json entry = gss::Json::object(), paths = gss::Json::object();
            paths.set("saves", "/pc/saves").set("mods", "/pc/mods");
            entry.set("deviceName", "Desktop").set("paths", paths).set("launchMode", "direct").set("updatedAt", "2023-11-10T10:00:00.000Z");
            game.member("devices").set("pc-1", entry);
            gss::Json games = gss::Json::array();
            games.push(game);
            lib.set("games", games);
            cloud.put("/cloud", "library.json", lib.dump(true));
        }
        auto slots = [&]() { const gss::Json lib = library(); return lib.get("games").items()[0].get("slots"); };
        check(slots().items().size() == 2, "(setup) the game has two save locations in the library");
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
        for (int i = 0; i < 6; ++i) { d.press(Key::Up); }
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);   // the first game
        d.pump([&]() { return false; }, 400);
        if (d.app->screen_depth() < 2) { d.press(Key::Down); d.press(Key::Accept); d.pump([&]() { return false; }, 400); }
        check(d.app->screen_depth() == 2, "(setup) the game's page is open");
        d.press(Key::Down); d.press(Key::Right);                     // the buttons: Sync now, Edit, More
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title().rfind("Edit ", 0) == 0, "Edit opens its page: " + d.app->screen_title());
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Down);  // "Name", the heading, "Where its saves are on this device", "Save locations"
        d.press(Key::Accept);
        d.pump([&]() { return d.app->screen_title().rfind("Save locations of", 0) == 0; }, 3000);
        check(d.app->screen_title().rfind("Save locations of", 0) == 0, "the Edit page opens the save locations: " + d.app->screen_title());
        // the first location is the one this device syncs: rows Name, On Desktop, Only these files, Leave out (no Remove for it)
        d.press(Key::Down); d.press(Key::Accept);                    // Name
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_depth() == 5, "a location's name asks for text");
        d.press(Key::Alt2); d.press(Key::Alt2); d.press(Key::Alt2); d.press(Key::Alt2); d.press(Key::Alt2); d.press(Key::Alt2);   // "Saves" is deleted
        for (const char c : std::string("Farm")) { d.app->handle(Event::text(static_cast<uint32_t>(c))); }
        d.press(Key::Accept);
        d.pump([&]() { return slots().items()[0].get("label").str() == "Farm"; }, 4000);
        check(slots().items()[0].get("label").str() == "Farm" && slots().items()[0].get("key").str() == "saves", "renaming keeps the key and changes the label for every device");
        d.pump([&]() { return d.app->screen_title().rfind("Save locations of", 0) == 0 && d.app->screen_depth() == 4; }, 3000);
        // its filters: "Only these files" takes a comma-separated list (typed with the symbols page of the keyboard)
        for (int i = 0; i < 4; ++i) { d.press(Key::Down); }          // Name, Folder on this device, On Desktop, Only these files
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        for (int i = 0; i < 5; ++i) { d.press(Key::Alt2); }          // the recipe's own filter ("*.dat") is there to begin with: clear it
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Down);   // the keyboard starts on its second row: the bottom row is three down
        d.press(Key::Right); d.press(Key::Accept);                   // Symbols: the keyboard shows the symbols page
        d.press(Key::Up); d.press(Key::Up); d.press(Key::Up); d.press(Key::Up);   // its first row ("@" under the first key pressed)
        for (int i = 0; i < 6; ++i) { d.press(Key::Right); }
        d.press(Key::Accept);                                        // "*"
        for (const char c : std::string(".sav, *.xml")) { d.app->handle(Event::text(static_cast<uint32_t>(c))); }
        d.press(Key::Accept);
        d.pump([&]() { return slots().items()[0].get("include").items().size() == 2; }, 4000);
        const gss::Json filtered = slots();
        check(filtered.items()[0].get("include").items().size() == 2 && filtered.items()[0].get("include").items()[0].str() == "*.sav" && filtered.items()[0].get("include").items()[1].str() == "*.xml", "the filters are saved as a list: " + filtered.items()[0].dump());
        check(filtered.items()[1].get("label").str() == "Mods", "and the other location is as it was");
        d.pump([&]() { return d.app->screen_title().rfind("Save locations of", 0) == 0 && d.app->screen_depth() == 4; }, 3000);
        // the second location has no folder on this device: it is not synced here until one is chosen
        const std::string gameKey = library().get("games").items()[0].get("id").str();
        auto cloud_mods = [&](const std::string &file) { std::string out; saved_in_cloud(cloud, "games/" + gameKey + "/current/mods/" + file, out); return out; };
        d.disk.put("/aaa", "a.cfg", "mod settings");
        d.disk.put("/Zeta", "z.cfg", "a folder with a capital: it must not jump ahead of the lowercase ones (case does not split the list)");
        check(cloud_mods("a.cfg").empty(), "(setup) nothing of the second location is in the cloud");
        for (int i = 0; i < 8; ++i) { d.press(Key::Down); }          // ... the second location's "Folder on this device"
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 400);
        d.press(Key::Down); d.press(Key::Accept);                    // the picker starts at the top: its first folder, "aaa"
        d.pump([&]() { return false; }, 300);
        d.press(Key::Alt1);                                          // this folder
        d.pump([&]() { return !library().get("games").items()[0].get("devices").get("dev-a").get("paths").get("mods").str().empty(); }, 4000);
        check(library().get("games").items()[0].get("devices").get("dev-a").get("paths").get("mods").str() == "/aaa", "the folder is kept for this device in the library, next to the other location's: " + library().get("games").items()[0].get("devices").get("dev-a").dump());
        check(library().get("games").items()[0].get("devices").get("dev-a").get("paths").has("saves"), "and the first location's folder is still there");
        d.pump([&]() { return d.app->screen_title().rfind("Save locations of", 0) == 0 && d.app->screen_depth() == 4; }, 3000);
        // the game is synced as a whole now: the second location's files go to their own place in the game's cloud folder
        for (int i = 0; i < 60 && cloud_mods("a.cfg").empty(); ++i) { clock.time += 30; d.wait(40); }
        check(cloud_mods("a.cfg") == "mod settings", "the second location is synced with the game");
        check(!cloud_save(cloud).empty(), "and the first location still is");
        // another device's change to the second location comes down here
        {
            std::string manifestText;
            cloud.read("/cloud", "games/" + gameKey + "/manifest.json", manifestText);
            check(manifestText.find("mods/a.cfg") != std::string::npos, "the manifest names the file under its location");
        }
        // a location of the game's own can be added with a folder
        d.disk.put("/aab", "e.dat", "extra");
        for (int i = 0; i < 20; ++i) { d.press(Key::Down); }
        d.press(Key::Accept);                                        // Add a save location
        d.pump([&]() { return false; }, 300);
        for (const char c : std::string("Screenshots")) { d.app->handle(Event::text(static_cast<uint32_t>(c))); }
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 400);
        d.press(Key::Down); d.press(Key::Down); d.press(Key::Accept);   // the picker's first folders are "aaa" and "aab"
        d.pump([&]() { return false; }, 300);
        d.press(Key::Alt1);
        d.pump([&]() { return slots().items().size() == 3; }, 4000);
        check(slots().items().size() == 3 && slots().items()[2].get("key").str() == "screenshots" && slots().items()[2].get("label").str() == "Screenshots", "Add makes a new save location");
        check(library().get("games").items()[0].get("devices").get("dev-a").get("paths").get("screenshots").str() == "/aab", "with this device's folder for it");
        for (int i = 0; i < 60; ++i) { std::string t; if (saved_in_cloud(cloud, "games/" + gameKey + "/current/screenshots/e.dat", t)) { break; } clock.time += 30; d.wait(40); }
        { std::string t; check(saved_in_cloud(cloud, "games/" + gameKey + "/current/screenshots/e.dat", t) && t == "extra", "and it is synced too"); }
        d.pump([&]() { return d.app->screen_title().rfind("Save locations of", 0) == 0 && d.app->screen_depth() == 4; }, 3000);
        // a location this device does not sync (the second) can be removed; the main one cannot
        for (int i = 0; i < 13; ++i) { d.press(Key::Down); }         // the second location's rows: heading, Name, Folder, On Desktop, Only, Leave out, Stop syncing, Remove
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        check(d.app->screen_title() == "Remove save location", "removing asks first: " + d.app->screen_title());
        d.press(Key::Accept);                                        // Cancel
        d.pump([&]() { return false; }, 300);
        check(slots().items().size() == 3, "Cancel removes nothing");
        d.press(Key::Accept);
        d.pump([&]() { return false; }, 300);
        d.press(Key::Right); d.press(Key::Accept);                   // Remove
        d.pump([&]() { return slots().items().size() == 2; }, 4000);
        check(slots().items().size() == 2 && slots().items()[0].get("key").str() == "saves", "the location is removed from the library");
        check(!library().get("games").items()[0].get("devices").get("dev-a").get("paths").has("mods"), "with this device's folder for it");
        check(library().get("games").items()[0].get("devices").get("dev-a").get("paths").has("saves"), "and this device keeps its folder for the main one");
        d.pump([&]() { return false; }, 1500);
        while (d.app->screen_depth() > 1) { d.press(Key::Back); }
    }

    // ---- "Library sharing" off: this device keeps the list for itself, its saves still sync, and on again the two lists become one ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        auto shared = [&]() { std::string t; cloud.read("/cloud", "library.json", t); return t; };
        const std::string before = shared(), libraryId = carryover_library_id(a.app->model(), "insaniquarium");
        check(!before.empty() && !libraryId.empty(), "(setup) the game is in the shared library");
        a.app->model().config.set("share_library", false); a.app->model().save_config();
        std::string error, own;
        clock.time += 60;                            // the newer change counts
        check(carryover_rename_game(a.app->model(), "insaniquarium", libraryId, "Only here", error), "renamed: " + error);
        check(shared() == before && a.disk.read("/data", "library.json", own) && own.find("Only here") != std::string::npos, "with sharing off the change stays on this device");
        clock.time += 600;
        a.set_save("played while not sharing");
        a.press(Key::Alt2);
        a.pump([&]() { return cloud_save(cloud) == "played while not sharing"; }, 10000);
        check(cloud_save(cloud) == "played while not sharing" && shared() == before, "its saves are synced all the same");
        a.settle();
        a.app->model().config.set("share_library", true); a.app->model().save_config();
        a.set_save("shared again");
        clock.time += 600;
        a.press(Key::Alt2);
        a.pump([&]() { return shared().find("Only here") != std::string::npos && !a.disk.read("/data", "library.json", own); }, 10000);
        check(shared().find("Only here") != std::string::npos && !a.disk.read("/data", "library.json", own), "on again, what changed here is in the shared library and the copy is gone");
    }

    // ---- the device's own library is never taken for missing, and never thrown away ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        Model &m = a.app->model();
        const std::string libraryId = carryover_library_id(m, "insaniquarium");
        std::string error, own, text;
        m.config.set("share_library", false); m.save_config();
        clock.time += 60;
        check(carryover_rename_game(m, "insaniquarium", libraryId, "Only here", error) && a.disk.read("/data", "library.json", own), "(setup) the device has its own library: " + error);
        auto name_here = [&]() { std::string problem; gss::carryover::Library l; gss::carryover::GameInfo g; auto c = m.open_cloud(problem); return c && gss::carryover::read_library(*c, l, problem) && l.game(libraryId, g) ? g.name : "(" + problem + ")"; };
        a.disk.unreadable.insert("/data/library.json");
        check(name_here().compare(0, 1, "(") == 0, "a library that cannot be read now is an error, not a missing one: " + name_here());
        a.disk.unreadable.clear();
        check(a.disk.read("/data", "library.json", text) && text == own && name_here() == "Only here", "and it is still as it was");
        // the power went between removing the old file and renaming the new one
        a.disk.put("/data", "library.json.gss-tmp", own); a.disk.remove("/data", "library.json");
        check(name_here() == "Only here", "the new file of a write that was cut off is used: " + name_here());
        clock.time += 60;
        check(carryover_rename_game(m, "insaniquarium", libraryId, "Still here", error) && name_here() == "Still here", "and can be changed again: " + error);
        a.disk.put("/data", "library.json.gss-tmp", own.substr(0, own.size() / 2)); a.disk.remove("/data", "library.json");
        check(name_here() != "Still here" && name_here().compare(0, 1, "(") != 0, "half a file is no library: it starts from the shared one, as the first time");
        // shared again
        a.disk.put("/data", "library.json", own.substr(0, own.size() / 2));
        m.config.set("share_library", true); m.save_config();
        a.disk.unreadable.insert("/data/library.json");
        name_here();
        a.disk.unreadable.clear();
        check(a.disk.read("/data", "library.json", text), "one that cannot be read now waits for the next time");
        name_here();
        check(!a.disk.read("/data", "library.json", text) && a.disk.read("/data", "library-damaged.json", text) && text == own.substr(0, own.size() / 2), "a damaged one is set aside, not deleted");
    }

    // ---- a recipe that belonged to one library game is set up as another: nothing of the first one's binding is used ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        Model &m = a.app->model();
        const std::string first = carryover_library_id(m, "insaniquarium");
        std::string error, second, before, out;
        { std::string problem; auto c = m.open_cloud(problem); check(gss::carryover::update_library(*c, [&](gss::carryover::Library &l, std::string &e) { second = l.add_game("The Other One", "", "x", gss::carryover::format_time(clock.time), e); return e.empty(); }, error), "(setup) another library game: " + error); }
        a.settle();
        auto saved = [&](const std::string &id) { std::string t; saved_in_cloud(cloud, "games/" + id + "/current/saves/user1.dat", t); return t; };
        before = saved(first);
        check(!first.empty() && !before.empty(), "(setup) the first one has saves in the cloud");
        m.remove_game("insaniquarium"); a.wait(300);
        carryover_link_game(m, "insaniquarium", first);
        check(carryover_library_id(m, "insaniquarium") == first && a.disk.read("/data", "carryover.json", out) && out.find("\"key\"") != std::string::npos, "the same game again keeps what is known of it");
        carryover_link_game(m, "insaniquarium", second);
        check(carryover_library_id(m, "insaniquarium") == second, "it is the other game from now on: " + carryover_library_id(m, "insaniquarium"));
        a.set_save("for the other game"); clock.time += 60;                      // well within the time a binding is trusted
        m.set_root("insaniquarium", "mac-portable", "/saves"); m.revision++;
        a.pump([&]() { return saved(second) == "for the other game"; }, 10000);
        check(saved(second) == "for the other game" && saved(first) == before, "its saves go to the other game's folder and the first one's stay: " + saved(second) + " / " + saved(first));
    }

    // ---- a game from the database: one file's pattern does not count for a place that is a whole folder ----
    if (part())
    {
        MemoryFiles cloud; gss::FakeClock clock;
        Device d(cloud, clock, "Handheld", "dev-h", false);
        std::string error;
        auto include = [&](const char *name, std::vector<std::string> paths)
        {
            gss::DbGame g; g.name = name; g.paths = std::move(paths);
            const std::string id = recipe_from_db(d.app->model(), g, error);
            const GameEntry *e = d.app->model().find(id);
            return e && e->location ? e->location->include : std::vector<std::string>{"? " + error};
        };
        check(include("Mixed Places", {"<home>/mixed/prefs.dat", "<home>/mixed/saves"}) == std::vector<std::string>{"*"}, "a file and a whole folder: everything in the one that is chosen");
        check(include("One File", {"<home>/onefile/prefs.dat"}) == std::vector<std::string>{"prefs.dat"}, "one file: only that");
    }

    // ---- covers: one too big for this device is left alone, and one chosen while the search for another was under way is shown ----
    if (part())
    {
        struct HeldHttp : gss::Http
        {
            std::atomic<bool> held{true};
            std::atomic<int> asked{0};
            gss::HttpResponse perform(const gss::HttpRequest &) override { ++asked; while (held) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); } gss::HttpResponse out; out.status = 404; return out; }
        } http;
        const std::string png(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len);
        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        std::string error, name, text;
        {
            Model &m = a.app->model();
            std::string id;
            auto c = m.open_cloud(error);
            check(gss::carryover::update_library(*c, [&](gss::carryover::Library &l, std::string &e) { id = l.add_game("Big Cover", "", "x", gss::carryover::format_time(clock.time), e); l.set_cover(id, "big.png", gss::carryover::format_time(clock.time), e); return e.empty(); }, error), "(setup) a game with a cover: " + error);
            gss::carryover::Library library;
            std::map<std::string, std::string> names; std::vector<CoverTransfer> transfers;
            a.disk.put("/data", "covers/big.png", png);
            cloud.put("/cloud", "covers/big.png", std::string((16u << 20) + 1, 'x'));
            a.disk.mtimes["/data/covers/big.png"] = 1; 
            check(gss::carryover::read_library(*c, library, error), "(setup) read: " + error);
            read_chosen_covers(m, *c, library, names, transfers);
            check(names[id] == "big.png" && transfers.empty(), "a newer cover too big for this device is neither fetched nor replaced by the older one here");
            cloud.put("/cloud", "covers/big.png", "smaller");
            c = m.open_cloud(error);
            read_chosen_covers(m, *c, library, names, transfers);
            check(transfers.size() == 1 && !transfers[0].up, "one that is not too big is fetched");
        }
        a.kill(); a.plat.http = &http; a.start();
        a.app->model().find("insaniquarium")->recipe.store_app_id = "777";
        a.pump([&]() { return http.asked > 0; }, 8000);
        check(http.asked > 0, "(setup) a picture is being looked for");
        while (a.app->model().covers["insaniquarium"].loading == false && http.asked < 50) { http.held = false; a.wait(50); http.held = true; a.wait(50); if (a.app->model().covers["insaniquarium"].tried) { break; } }
        check(a.app->model().covers["insaniquarium"].loading, "(setup) it is this game's");
        a.app->handle(Event::press(Key::Accept)); a.app->update(0.016f);            // the game's page: the library does not look any more
        check(a.app->screen_depth() == 2, "(setup) the game's page is open");
        http.held = false;
        a.wait(500);
        Model &m = a.app->model();
        check(choose_cover(m, "insaniquarium", "", png, name, error), "a cover is chosen: " + error);
        cover_was_chosen(m, "insaniquarium", "", name);
        a.press(Key::Back);
        a.pump([&]() { return m.covers["insaniquarium"].chosen; }, 4000);
        check(m.covers["insaniquarium"].chosen, "and shown at once, although the search before it found nothing");
        a.kill();
    }

    // ---- "Find on Steam" on the Edit page: the game takes the store's name and id, here and in the shared library; "Unlink" takes the id away ----
    if (part())
    {
        struct Store : gss::Http
        {
            std::string last;
            int status{200};
            gss::HttpResponse perform(const gss::HttpRequest &request) override
            {
                gss::HttpResponse out;
                out.status = 404;
                if (request.url.find("store.steampowered.com/api/storesearch") == std::string::npos) { return out; }
                last = request.url;
                out.status = status;
                out.body = R"({"total":2,"items":[{"type":"app","name":"Insaniquarium Deluxe","id":3320},{"type":"bundle","name":"A bundle","id":7},{"type":"app","name":"Insaniquarium Soundtrack","id":3321}]})";
                return out;
            }
        } store;
        std::vector<SteamMatch> found; std::string error;
        check(steam_search(store, "Zoo & Co", found, error) && found.size() == 2 && found[0].app_id == "3320" && found[1].name == "Insaniquarium Soundtrack", "the store's games, not its bundles");
        check(store.last.find("term=Zoo%20%26%20Co") != std::string::npos, "the name is written safely into the address: " + store.last);
        store.status = 500;
        check(!steam_search(store, "x y", found, error) && error.find("500") != std::string::npos, "a store that is down says so: " + error);
        store.status = 200;

        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        a.kill(); a.plat.http = &store; a.start(); a.settle();
        auto in_library = [&](const char *field) { std::string t; cloud.read("/cloud", "library.json", t); gss::Json j; gss::Json::parse(t, j); return j.get("games").items().empty() ? std::string("?") : j.get("games").items()[0].get(field).str(); };
        auto steam_here = [&]() { const GameEntry *g = a.app->model().find("insaniquarium"); return g ? g->recipe.store_app_id : std::string("?"); };
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::Accept); a.wait(400);                         // its page
        a.press(Key::Down); a.press(Key::Right); a.press(Key::Right); a.press(Key::Accept); a.wait(300);   // Play, Sync now, Edit
        check(a.app->screen_title().compare(0, 5, "Edit ") == 0, "(setup) the Edit page: " + a.app->screen_title());
        const bool wasLinked = !steam_here().empty();
        a.press(Key::Down); a.press(Key::Accept);                  // "Find on Steam"
        if (wasLinked) { a.wait(200); a.press(Key::Accept); }      // a linked game asks: find another, or unlink
        a.pump([&]() { return a.app->screen_title() == "Find on Steam" && !a.app->busy(); }, 3000); a.wait(300);
        a.press(Key::Down); a.press(Key::Accept);                  // the second one
        a.pump([&]() { return a.app->screen_title() == "Edit Insaniquarium Soundtrack"; }, 4000);
        check(a.app->screen_title() == "Edit Insaniquarium Soundtrack" && steam_here() == "3321", "the game takes the store's name and id: " + a.app->screen_title() + " " + steam_here());
        check(in_library("storeAppId") == "3321" && in_library("name") == "Insaniquarium Soundtrack", "and so does the shared library: " + in_library("storeAppId"));
        a.wait(300);
        a.press(Key::Down); a.press(Key::Accept); a.wait(300);
        a.press(Key::Down); a.press(Key::Accept);                  // "Unlink"
        a.pump([&]() { return steam_here().empty(); }, 4000); a.wait(300);
        check(steam_here().empty() && in_library("storeAppId").empty() && in_library("name") == "Insaniquarium Soundtrack", "unlinked: the id is gone in both, the name stays");
        a.set_save("after the unlink"); clock.time += 8 * 24 * 3600;
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::Alt2); a.pump([&]() { return cloud_save(cloud) == "after the unlink"; }, 10000); a.wait(300);
        check(cloud_save(cloud) == "after the unlink" && in_library("storeAppId").empty() && steam_here().empty(), "and it stays unlinked with the next sync");
        a.kill();                                                  // before the store it asks goes
    }

    // ---- covers: chosen from SteamGridDB on one device, shown on the other, through the shared library and the cloud's covers/ folder ----
    if (part())
    {
        const std::string png(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len), jpg(reinterpret_cast<const char *>(kJpg120x56), kJpg120x56_len);
        struct GridHttp : gss::Http
        {
            std::string png, last, key;
            int status{200};
            gss::HttpResponse perform(const gss::HttpRequest &request) override
            {
                gss::HttpResponse out;
                out.status = 404;
                auto has = [&](const char *part) { return request.url.find(part) != std::string::npos; };
                if (has("www.steamgriddb.com/api/v2/"))
                {
                    last = request.url; key.clear();
                    for (const auto &[name, value] : request.headers) { if (name == "Authorization") { key = value; } }
                    if (key != "Bearer good") { out.status = 401; out.body = R"({"success":false,"errors":["Invalid key format"]})"; return out; }
                    out.status = status;
                    if (has("/search/")) { out.body = R"({"success":true,"data":[{"id":9,"name":"Zoo","release_date":1191999600},{"id":10,"name":"Zoo 2"},{"id":0,"name":"broken"}]})"; }
                    else { out.body = R"({"success":true,"data":[{"id":1,"url":"https://cdn2.steamgriddb.com/grid/one.png","thumb":"https://cdn2.steamgriddb.com/thumb/one.jpg"},{"id":2,"url":"https://evil.example/grid/two.png"},{"id":3,"url":"https://cdn2.steamgriddb.com/grid/three.png","thumb":"http://cdn2.steamgriddb.com/t.jpg"}]})"; }
                }
                else if (has("cdn2.steamgriddb.com/")) { out.status = 200; out.body = png; }
                return out;
            }
        } http;
        http.png = png;
        std::string error; std::vector<GridGame> games; std::vector<GridImage> images;
        check(!grid_test_key(http, "bad", error) && error == "SteamGridDB rejected the API key", "a wrong key is told: " + error);
        check(!grid_test_key(http, "", error) && error.find("add your SteamGridDB") == 0, "no key: " + error);
        check(grid_test_key(http, "good", error), "a good key works");
        check(grid_search(http, "good", "Zoo & Co/..", games, error) && games.size() == 2 && games[0].year == 2007 && games[1].year == 0, "games by name");
        check(http.last.find("/autocomplete/Zoo%20%26%20Co%2F%2E%2E") != std::string::npos, "the name is written safely into the address: " + http.last);
        check(grid_covers(http, "good", 9, "", images, error) && images.size() == 2 && images[1].id == 3 && images[1].thumb.empty(), "only pictures from its own servers");
        check(!grid_covers(http, "good", 0, "12/../x", images, error), "a Steam id is digits");
        http.status = 404; check(grid_covers(http, "good", 9, "", images, error) && images.empty(), "none is not an error");
        http.status = 500; check(!grid_covers(http, "good", 9, "", images, error) && error.find("500") != std::string::npos, "a site that is down says so");
        http.status = 200;
        for (const char *bad : {"http://cdn2.steamgriddb.com/a.png", "https://steamgriddb.com.evil.example/a", "https://a@steamgriddb.com/", "https://evilsteamgriddb.com/a", "https://evil.example\\.steamgriddb.com/a"}) { check(!grid_image_url(bad), std::string("not fetched: ") + bad); }
        check(grid_image_url("https://CDN2.SteamGridDB.com/a.png") && grid_image_url("https://steamgriddb.com/a"), "its own servers are");

        MemoryFiles cloud; gss::FakeClock clock;
        Device a(cloud, clock, "Handheld", "dev-a");
        a.settle();
        a.play_from_home(); a.pump([&]() { return a.starts > 0; }); a.running = false; a.pump([&]() { return !a.marker(); }, 10000); a.wait(500);
        a.kill(); a.plat.http = &http; a.start(); a.settle();
        a.app->model().config.set("steamgriddb_key", "good"); a.app->model().save_config();
        const std::string libraryId = carryover_library_id(a.app->model(), "insaniquarium"), file = libraryId + ".png";
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.press(Key::Accept); a.wait(400);
        a.press(Key::Down); a.press(Key::Right); a.press(Key::Right); a.press(Key::Accept); a.wait(300);   // Edit
        a.press(Key::Down); a.press(Key::Down); a.press(Key::Accept); a.wait(200);                         // Cover
        check(a.app->screen_title() == "Cover", "(setup) the cover's choices: " + a.app->screen_title());
        a.press(Key::Down); a.press(Key::Accept);                                                          // Find cover...
        a.pump([&]() { return a.app->screen_title() == "Find artwork on SteamGridDB" && !a.app->busy(); }, 3000); a.wait(600);
        const bool byName = http.last.find("/search/") != std::string::npos;
        if (byName) { a.press(Key::Accept); a.pump([&]() { return http.last.find("/grids/") != std::string::npos && !a.app->busy(); }, 3000); a.wait(600); }
        check(http.last.find("/grids/") != std::string::npos && http.last.find("webp") == std::string::npos, "covers are asked for, in forms we can show: " + http.last);
        a.press(Key::Right); a.press(Key::Accept);
        std::string got, text;
        a.pump([&]() { return a.app->screen_title().compare(0, 5, "Edit ") == 0; }, 4000); a.wait(300);
        check(a.disk.read("/data", "covers/" + file, got) && got == png, "the picture is kept on the device");
        check(cloud.read("/cloud", "covers/" + file, got) && got == png, "and in the cloud's covers folder");
        check(cloud.read("/cloud", "library.json", text) && text.find("\"cover\"") != std::string::npos && text.find(file) != std::string::npos, "and the shared library names it");
        while (a.app->screen_depth() > 1) { a.press(Key::Back); }
        a.wait(800);
        check(a.app->model().covers["insaniquarium"].chosen && a.app->model().covers["insaniquarium"].image, "the library shows the chosen one");

        // another device: the game is only in the shared library there, with its cover
        clock.time += 60;
        Device b(cloud, clock, "Deck", "dev-b");
        b.app->model().config.set("share_covers", false); b.app->model().save_config();
        b.settle(); b.wait(1500);
        check(!b.disk.read("/data", "covers/" + file, got), "with covers kept to the device nothing is downloaded");
        b.app->model().config.set("share_covers", true); b.app->model().save_config(); b.app->model().shared_wanted = true;
        b.pump([&]() { return b.disk.read("/data", "covers/" + file, got); }, 6000); b.wait(800);
        check(got == png, "the other device downloads it");
        const std::string shown = b.app->model().find("insaniquarium") && b.app->model().find("insaniquarium")->added ? "insaniquarium" : "shared:" + libraryId;
        b.pump([&]() { return b.app->model().covers[shown].chosen; }, 4000);
        check(b.app->model().covers[shown].chosen, "and shows it for " + shown);

        // replaced there by a picture of another kind
        std::string name;
        clock.time += 60;
        check(!choose_cover(b.app->model(), "insaniquarium", libraryId, "RIFF....WEBPVP8 not a picture we read", name, error) && !error.empty(), "what cannot be shown is refused: " + error);
        check(choose_cover(b.app->model(), "insaniquarium", libraryId, jpg, name, error) && name == libraryId + ".jpg", "a JPEG gets its own name " + name);
        cover_was_chosen(b.app->model(), "insaniquarium", libraryId, name);
        check(!b.disk.read("/data", "covers/" + file, got) && b.disk.read("/data", "covers/" + name, got), "the old file goes from the device");
        a.app->model().shared_wanted = true;
        a.pump([&]() { return a.disk.read("/data", "covers/" + name, got); }, 6000); a.wait(500);
        check(got == jpg, "the first device follows");

        // a missing copy in the cloud is put back; nothing is copied twice
        cloud.remove("/cloud", "covers/" + name);
        a.app->model().shared_wanted = true;
        a.pump([&]() { std::string t; return cloud.read("/cloud", "covers/" + name, t); }, 6000);
        check(cloud.read("/cloud", "covers/" + name, got) && got == jpg, "a cover the cloud lacks is uploaded");
        a.wait(500);
        const int64_t stamp = cloud.mtimes["/cloud/covers/" + name], mine = a.disk.mtimes["/data/covers/" + name];
        a.app->model().shared_wanted = true; a.wait(1500);
        check(cloud.mtimes["/cloud/covers/" + name] == stamp && a.disk.mtimes["/data/covers/" + name] == mine, "and then left alone");

        // deleted for good: the picture goes with the game
        check(carryover_trash_game(a.app->model(), libraryId, error) && cloud.read("/cloud", "covers/" + name, got), "in the trash it keeps its cover");
        check(carryover_delete_game_forever(a.app->model(), libraryId, false, error) && !cloud.read("/cloud", "covers/" + name, got) && !a.disk.read("/data", "covers/" + name, got), "for good, it is gone here and in the cloud: " + error);

        // a game that is not in the shared library: the cover is this device's
        check(choose_cover(a.app->model(), "some/game", "", png, name, error) && a.disk.read("/data", "covers/" + name, got), "without a library the cover is kept here: " + name);
        a.kill(); b.kill();
    }

    // ---- which layout a device uses is decided once: new installs use Carryover's, installs with games keep theirs, a choice is never changed ----
    if (part())
    {
        auto layout = [&](const std::string &configText, bool &written, std::string &deviceId) {
            MemoryFiles disk, cloud; gss::FakeClock clock; gss::ZlibCodec codec;
            Service service(cloud);
            Platform plat;
            plat.id = "baseos"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
            if (!configText.empty()) { disk.put("/data", "config.json", configText); }
            Model model(plat);
            model.load();
            std::string saved;
            written = disk.read("/data", "config.json", saved) && saved.find("\"carryover\"") != std::string::npos;
            deviceId = model.device_id();
            return carryover_enabled(model);
        };
        bool written = false; std::string id;
        check(layout("", written, id) && written && !id.empty(), "a new install uses Carryover's layout, writes the choice down and has a device id");
        check(!layout(R"({"games":{"insaniquarium":{"root":"/saves"}}})", written, id) && written, "an install that already has a game keeps the layout it was using, and writes that down");
        check(layout(R"({"games":{"insaniquarium":{"root":"/saves"}},"carryover":true,"device_id":"x"})", written, id) && id == "x", "a device that chose Carryover's layout keeps it and its id");
        check(!layout(R"({"carryover":false})", written, id), "a device that chose the old layout is not switched, even with no games");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
