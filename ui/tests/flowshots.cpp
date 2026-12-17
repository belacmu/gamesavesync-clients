// Screenshots of the "add a Switch game" flow, with a fake console that has a few games installed and a shared library with a PC game in it. For looking at: does it look
// right and make sense?   make flowshots   ->   build/flow/*.bmp
#include "gssui/app.hpp"
#include "gss/json.hpp"
#include "screenshot.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../core/testsupport/zlibcodec.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace gssui;
using gss::MemoryFiles;

namespace
{
    class Service : public CloudService
    {
        public:
            explicit Service(gss::FileAccess &files) : m_files(files) {}
            bool ready(std::string &) override { return true; }
            bool signed_in() override { return true; }
            std::unique_ptr<gss::Cloud> open(std::string &) override { return std::make_unique<gss::FolderCloud>(m_files, "/cloud"); }
            bool begin_sign_in(gss::DeviceCode &, std::string &) override { return false; }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Error; }
            void sign_out() override {}
            std::string name() const override { return "Google Drive"; }
        private:
            gss::FileAccess &m_files;
    };

    const char *STARDEW = R"RCP({"schema":1,"id":"stardew-valley","name":"Stardew Valley","links":{"steam":413150},"locations":[
        {"id":"switch-save","platform":"switch","group":"pc","app":"Stardew Valley (Switch)","paths":["nxsave:0100E65002BB8000"],"include":["*/*"],"exclude":["*_old"]},
        {"id":"mac","platform":"mac","app":"Stardew Valley (Steam)","paths":["~/.config/StardewValley/Saves"],"include":["*/*"]}]})RCP";
    const char *INSANIQUARIUM = R"RCP({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
        {"id":"switch-nx","platform":"switch","app":"insaniquarium_nx (homebrew port)","paths":["sdmc:/switch/insaniquarium/userdata"],"include":["*.dat"],
         "launch":{"exe":"switch:0100ABCDEF012000"}}]})RCP";

    const char *LIBRARY = R"({"version":2,"games":[
      {"id":"11111111-2222-4333-8444-555555555555","name":"Celeste","storeAppId":"504230","slots":[{"key":"saves","label":"Saves"}],
       "devices":{"pc-1":{"deviceName":"Desktop","launchMode":"direct","paths":{"saves":"/home/me/.local/share/Celeste/Saves"},"updatedAt":"2026-11-12T10:00:00Z"}},
       "createdAt":"2026-11-12T10:00:00Z","updatedAt":"2026-11-12T10:00:00Z"},
      {"id":"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee","name":"Mario Kart 8 Deluxe","emulators":[{"emulatorId":"99999999-8888-4777-8666-555555555555","slots":[{"key":"saves","label":"Saves"}]}],
       "devices":{"pc-1":{"deviceName":"Desktop","launchMode":"direct","emulators":{"99999999-8888-4777-8666-555555555555":{"paths":{"saves":"/eden/save"}}},"updatedAt":"2026-11-14T10:00:00Z"}},
       "createdAt":"2026-11-14T10:00:00Z","updatedAt":"2026-11-14T10:00:00Z"}],
      "emulators":[{"id":"99999999-8888-4777-8666-555555555555","name":"Eden","preset":"eden","devices":{"pc-1":{"updatedAt":"2026-11-14T10:00:00Z"}},"createdAt":"2026-11-14T10:00:00Z","updatedAt":"2026-11-14T10:00:00Z"}],
      "devices":{"pc-1":{"name":"Desktop","platform":"linux","updatedAt":"2026-11-12T10:00:00Z"}}})";

    struct Console
    {
        MemoryFiles disk, cloud;
        gss::FakeClock clock;
        gss::ZlibCodec codec;
        Service service{cloud};
        Platform plat;
        std::unique_ptr<App> app;
        std::string dir;
        int index{0};
        int w{1280}, h{720};

        Console(const std::string &outDir, bool withLibrary, int width, int height) : dir(outDir), w(width), h(height)
        {
            disk.put("/recipes", "stardew.json", STARDEW);
            disk.put("/recipes", "insaniquarium.json", INSANIQUARIUM);
            disk.put("/recipes", "games.tsv", "# gss-gamedb 1\nStardew Valley\t413150\t<xdgConfig>/StardewValley/Saves\n");
            plat.id = "switch"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.browse_root = "sdmc:/"; plat.controller_style = true; plat.default_device = "Switch";
            plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
            plat.launch_detached = true;
            plat.launch_start = [](const gss::LaunchSpec &, std::string &) { return true; };
            plat.list_titles = [](std::vector<TitleInfo> &out, std::string &)
            {
                out = {{"0100E65002BB8000", "Stardew Valley"}, {"01006F8002326000", "Animal Crossing: New Horizons"}, {"0100152000022000", "Mario Kart 8 Deluxe"},
                       {"01007EF00011E000", "The Legend of Zelda: Breath of the Wild"}, {"0100ABCDEF012000", "Insaniquarium Deluxe"}, {"0100A3D008C5C000", "Fire Emblem: Three Houses"}};
                return true;
            };
            // the saves the console really holds for a few of them (so the confirmation says how many files)
            disk.put("nxsave:01006F8002326000", "main.dat", std::string(900 * 1024, 'a'));
            disk.put("nxsave:01006F8002326000", "personal/player.dat", std::string(300 * 1024, 'b'));
            disk.put("nxsave:0100E65002BB8000", "Espresso_1/Espresso_1", std::string(2500 * 1024, 'c'));
            disk.put("nxsave:0100E65002BB8000", "Espresso_1/SaveGameInfo", "<Farmer/>");
            gss::Json cfg = gss::Json::object();
            cfg.set("device", "Switch").set("games", gss::Json::object());
            if (withLibrary) { cfg.set("carryover", true).set("device_id", "device-switch"); cloud.put("/cloud", "library.json", LIBRARY); }
            disk.put("/data", "config.json", cfg.dump(true));
            app = std::make_unique<App>(plat);
        }
        void pump(int ms)
        {
            for (int i = 0; i < ms / 2; ++i)
            {
                app->update(0.016f);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        void press(Key k, int settle = 150) { app->handle(Event::press(k)); app->update(0.016f); pump(settle); }
        void shot(const char *name)
        {
            for (int i = 0; i < 6; ++i) { app->update(0.016f); }
            Canvas canvas(w, h);
            app->draw(canvas);
            char path[256];
            std::snprintf(path, sizeof(path), "%s/%02d-%s-%dx%d.bmp", dir.c_str(), index++, name, w, h);
            write_bmp(canvas, path);
        }
    };

    void walk(const std::string &dir, bool withLibrary, int width, int height)
    {
        Console c(dir, withLibrary, width, height);
        c.pump(1500);
        c.shot("home-empty");
        c.press(Key::Accept, 100);
        c.shot("add-loading");
        c.pump(2500);
        c.shot("add-screen");
        // the row "Games on this console" is the first one on a console
        c.press(Key::Accept, 50);
        c.shot("console-loading");
        c.pump(2500);
        c.shot("console-list");
        c.press(Key::Accept, 300);          // the first game by name: Animal Crossing
        c.shot("confirm-add");
        c.press(Key::Right, 50);
        c.press(Key::Accept, 500);
        c.shot("added-message");
        c.press(Key::Accept, 300);
        c.pump(2500);
        c.shot("home-with-game");
        c.press(Key::Accept, 300);
        c.shot("game-screen");
    }
    // the second door: a homebrew program
    void walk_homebrew(const std::string &dir, int width, int height)
    {
        Console c(dir, true, width, height);
        c.pump(1500);
        c.press(Key::Accept, 100);
        c.pump(2500);
        c.press(Key::Down, 100);
        c.shot("add-screen");
        c.press(Key::Accept, 300);
        c.shot("which-program");
        c.press(Key::Accept, 300);                 // the first: Celeste, from the library
        c.pump(2500);
        c.shot("shortcut");
        c.press(Key::Down, 50);
        c.press(Key::Accept, 600);
        c.shot("where-are-its-saves");
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string dir = argc > 1 ? argv[1] : "build/flow";
    walk(dir + "/lib", true, 1280, 720);
    walk(dir + "/nolib", false, 1280, 720);
    walk(dir + "/small", true, 720, 480);
    walk_homebrew(dir + "/homebrew", 1280, 720);
    std::printf("saved %s\n", dir.c_str());
    return 0;
}
