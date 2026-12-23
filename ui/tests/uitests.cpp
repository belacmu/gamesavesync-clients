// UI tests that need no device:
//  1. Golden screens: every screen of the scripted tour, at every screen size we ship for, must match the stored picture hash
//     (UPDATE_GOLDEN=1 rewrites tests/golden.txt after a deliberate change; the pictures are written to build/ui-shots for looking at).
//  2. Layout: no text may be cut off sideways by its panel or the screen edge.
//  3. Controller only: random presses of the controller keys never crash anything, and "B" always gets you out of the app.
#include "rig.hpp"
#include "screenshot.hpp"
#include "../src/gamedb_ui.hpp"
#include "../src/model.hpp"
#include "../src/nav.hpp"
#include "../../core/testsupport/fakedrive.hpp"

#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

using namespace gssui;
using namespace gssui_test;

namespace
{
    int g_checks = 0, g_failures = 0;
    void check(bool ok, const std::string &what)
    {
        ++g_checks;
        if (!ok) { ++g_failures; std::printf("  FAIL %s\n", what.c_str()); }
    }

    uint64_t hash_canvas(const Canvas &c)
    {
        uint64_t h = 1469598103934665603ull;
        const uint32_t *p = c.pixels();
        for (size_t i = 0; i < static_cast<size_t>(c.width()) * static_cast<size_t>(c.height()); ++i) { h = (h ^ p[i]) * 1099511628211ull; }
        return h;
    }

    struct Rng
    {
        uint64_t s;
        explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 7) {}
        uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<uint32_t>(s >> 11); }
        int below(int n) { return static_cast<int>(next() % static_cast<uint32_t>(n)); }
    };
} // namespace

int main(int argc, char **argv)
{
    const std::string goldenPath = argc > 1 ? argv[1] : "tests/golden.txt";
    const std::string shotDir    = argc > 2 ? argv[2] : "build/ui-shots";
    const bool update            = std::getenv("UPDATE_GOLDEN") != nullptr;
    std::map<std::string, uint64_t> golden, seen;
    {
        std::ifstream in(goldenPath);
        std::string name; uint64_t value;
        while (in >> name >> std::hex >> value) { golden[name] = value; }
    }

    // Sizes: Switch docked/handheld and Mac window, the RG34XXSP, a small 4:3 handheld, a tall phone-like window.
    const std::pair<int, int> sizes[] = {{1280, 720}, {720, 480}, {640, 480}, {854, 480}, {480, 320}};
    std::set<std::string> overflowTexts;
    // Controller-only random walks are independent of everything else here, so they run in worker processes (UITEST_WORKERS, default 6) while this
    // process does the golden screens and the other checks. Each worker takes the seeds that are its number modulo the worker count.
    static const Key keys[] = {Key::Up, Key::Down, Key::Left, Key::Right, Key::Accept, Key::Back, Key::Alt1, Key::Alt2, Key::PageUp, Key::PageDown};   // not Menu: it quits, which would end a walk early
    auto walks = [&](int shard, int shards)
    {
    int stuck = 0;
    for (int seed = 1; seed <= 120 && stuck < 3; ++seed)
    {
        if (seed % shards != shard) { continue; }
        Rng rng(static_cast<uint64_t>(seed));
        Rig rig;
        if (seed % 2) { rig.seed_other_device(seed % 4 == 1); }
        rig.settle(300);
        const int w = sizes[seed % 5].first, h = sizes[seed % 5].second;
        for (int step = 0; step < 70 && !rig.app->wants_quit(); ++step)
        {
            rig.app->handle(Event::press(keys[rng.below(static_cast<int>(sizeof(keys) / sizeof(*keys)))]));
            for (int i = 0; i < 3; ++i) { rig.app->update(0.016f); }
            Canvas canvas(w, h);
            rig.app->draw(canvas);
            if (step % 7 == 0) { rig.settle(150); }
        }
        // B is always a way back: from wherever the walk ended, a handful of presses reaches the home screen, and from there
        // the Menu key (+) quits.
        int presses = 0;
        while (!rig.app->wants_quit() && rig.app->screen_depth() > 1 && presses < 25) { rig.press(Key::Back); ++presses; }
        if (!rig.app->wants_quit())
        {
            if (rig.app->screen_depth() != 1) { ++stuck; check(false, "seed " + std::to_string(seed) + ": 25 presses of B did not get back to the home screen"); continue; }
            rig.press(Key::Menu);
            if (!rig.app->wants_quit() && rig.app->screen_title() == "Close GameSaveSync?") { rig.press(Key::Right); rig.press(Key::Accept); }   // a sync is running: it asks
            check(rig.app->wants_quit(), "seed " + std::to_string(seed) + ": + on the home screen did not quit");
        }
        else { check(true, ""); }
    }
    };
    std::vector<pid_t> workers;
    {
        int count = 6;
        if (const char *w = std::getenv("UITEST_WORKERS")) { count = std::max(1, std::atoi(w)); }
        for (int shard = 0; shard < count; ++shard)
        {
            std::fflush(stdout);
            const pid_t pid = fork();
            if (pid == 0)
            {
                g_checks = 0; g_failures = 0;
                walks(shard, count);
                if (FILE *f = std::fopen(("/tmp/gss-uitest-walk-" + std::to_string(getpid())).c_str(), "w")) { std::fprintf(f, "%d %d\n", g_checks, g_failures); std::fclose(f); }
                std::fflush(stdout);
                _exit(0);
            }
            workers.push_back(pid);
        }
    }
    for (const auto &size : sizes)
    {
        const int w = size.first, h = size.second;
        int index = 0;
        walk_screens([&](Rig &rig, const std::string &name)
        {
            Canvas canvas(w, h);
            rig.app->draw(canvas);
            char key[128];
            std::snprintf(key, sizeof(key), "%02d-%s-%dx%d", index++, name.c_str(), w, h);
            seen[key] = hash_canvas(canvas);
            if (canvas.text_overflows() > 0)
            {
                for (const std::string &s : canvas.overflow_samples()) { overflowTexts.insert(std::string(key) + ": " + s); }
            }
            std::system(("mkdir -p " + shotDir).c_str());
            write_bmp(canvas, shotDir + "/" + key + ".bmp");
        });
    }
    for (const std::string &t : overflowTexts) { std::printf("  text cut off: %s\n", t.c_str()); }
    check(overflowTexts.empty(), "no text is cut off sideways (see above)");

    if (update)
    {
        std::ofstream out(goldenPath);
        for (const auto &[name, value] : seen) { out << name << " " << std::hex << value << std::dec << "\n"; }
        std::printf("golden file rewritten: %zu screens\n", seen.size());
    }
    else
    {
        for (const auto &[name, value] : seen)
        {
            auto found = golden.find(name);
            check(found != golden.end() && found->second == value, "screen changed or new: " + name + " (look at " + shotDir + "/" + name + ".bmp; UPDATE_GOLDEN=1 accepts it)");
        }
        for (const auto &[name, value] : golden) { check(seen.count(name) > 0, "screen no longer reached: " + name); }
    }


    // ---- the game database in the add-a-game flow: a recipe from a database game, and the Steam id for a game that has none ----
    {
        Platform plat;
        plat.id = "test"; plat.data_dir = "/d"; plat.recipe_dirs = {"/recipes"};
        plat.home_dir = "/home/deck"; plat.save_search_roots = {"/ports"};
        gss::MemoryFiles disk;
        gss::FakeClock clock;
        plat.files = &disk; plat.clock = &clock;
        disk.put("/recipes", "games.tsv", "# gss-gamedb 1\nCeleste\t504230\t<xdgData>/Celeste/Saves/*.celeste\nStardew Valley\t413150\t<xdgConfig>/StardewValley/Saves\nOther Game\t777\t<home>/.other/saves\n");
        disk.put("/home/deck/.config/StardewValley/Saves", "Farm_1/Farm_1", "x");
        disk.put("/ports/stardew/savedata/StardewValley/Saves", "Farm_2/Farm_2", "x");
        disk.put("/recipes", "other-game.json", R"({"schema":1,"id":"other-game","name":"Other Game","locations":[{"id":"somewhere","platform":"nowhere","paths":["/x"]}]})");
        Model model(plat);
        model.load();
        check(model.gamedb_root() == "/recipes", "the database is found in the recipe folder");
        const gss::GameDb *db = gamedb_for(model);
        check(db && db->size() == 3 && db->find("413150", "") != nullptr, "the database loads");
        std::string error;
        const std::string id = recipe_from_db(model, *db->find("413150", ""), error);
        check(id == "stardew-valley" && model.find(id) && model.find(id)->location, "a database game becomes a recipe that works on this platform");
        const GameEntry *added = model.find(id);
        check(added && added->recipe.store_app_id == "413150", "the recipe keeps the Steam id");
        const gss::Location *loc = added ? added->location : nullptr;
        check(loc && loc->group == "pc" && loc->paths.size() == 2, "it is a PC-compatible location with the standard folder and the port's folder");
        check(loc && loc->paths.size() == 2 && loc->paths[0] != loc->paths[1] && (loc->paths[0] == "/home/deck/.config/StardewValley/Saves" || loc->paths[1] == "/home/deck/.config/StardewValley/Saves"), "the standard save folder is offered");
        check(recipe_from_db(model, *db->find("413150", ""), error) == id, "asking again uses the recipe that is there");
        const std::string celeste = recipe_from_db(model, *db->find("504230", ""), error);
        const GameEntry *c = model.find(celeste);
        check(c && c->location && c->location->include == std::vector<std::string>{"*.celeste"}, "a file pattern in the template becomes the location's include");
        check(recipe_from_db(model, *db->find("777", ""), error) == "other-game-test", "a recipe that does not cover this platform does not block the database's");
        // a game with a recipe but no Steam id is matched by title: the id comes from the database (read in pieces, for the background job)
        Model fresh(plat);
        fresh.load();
        GameJob job;
        job.recipe.id = "stardew-by-hand"; job.recipe.name = "stardew VALLEY";
        job.locationId = "x";
        gss::DbGame known;
        check(gss::find_in_file(disk, fresh.gamedb_root(), "games.tsv", "", job.recipe.name, known) && known.steam_id == "413150", "a title without an id is found in the database by name");
    }

    // ---- messages on a one-line screen (NextUI's show2.elf draws a single unwrapped, centred line) ----
    {
        auto fits = [](const ScreenLine &l) { return static_cast<double>(l.text.size()) * 0.6 * l.fontSize <= 560 + 3 * 0.6 * l.fontSize; };
        const ScreenLine shortOne = line_for_screen("Stardew Valley saved to Drive");
        check(shortOne.text == "Stardew Valley saved to Drive" && shortOne.fontSize == 28, "a short message is shown as it is, at full size");
        const ScreenLine detail = line_for_screen("Stardew Valley updated from Drive (saved on Calebs MacBook)");
        check(detail.text == "Stardew Valley updated from Drive", "the bracketed detail is left off the screen (the activity list keeps it)");
        const ScreenLine longOne = line_for_screen("Insaniquarium Deluxe: a very long game name that goes on and on and on saved to Drive right now");
        check(longOne.text.size() <= 51 + 3 && longOne.text.substr(longOne.text.size() - 3) == "...", "a very long message is cut with dots");
        check(fits(longOne) && fits(detail) && fits(shortOne), "the line fits the usable width at its font size");
        check(longOne.fontSize >= 18 && longOne.fontSize <= 28, "the font size stays in range");
        check(line_for_screen("").text.empty() && line_for_screen("Saves (done)").text == "Saves", "empty and short bracket cases are safe");
        check(line_for_screen("Caf\xC3\xA9 \xC3\xA9\xC3\xA9\xC3\xA9 saved").text == "Caf\xC3\xA9 \xC3\xA9\xC3\xA9\xC3\xA9 saved", "non-ASCII text is not split inside a character");
        std::string accents; for (int i = 0; i < 80; ++i) { accents += "\xC3\xA9"; }
        const std::string cut = line_for_screen(accents).text;
        bool valid = true; for (size_t i = 0; i < cut.size(); ++i) { if ((static_cast<unsigned char>(cut[i]) & 0xC0) == 0x80 && (i == 0 || static_cast<unsigned char>(cut[i - 1]) < 0x80)) { valid = false; } }
        check(valid, "a long non-ASCII message is cut on a character boundary");
    }

    // ---- "can I play now?": the readiness sentence follows the games' states, worst first ----
    {
        Platform plat;
        plat.id = "test"; plat.data_dir = "/d";
        Model model(plat);
        GameEntry a, b;
        a.recipe.id = "a"; a.recipe.name = "Alpha"; a.added = true;
        b.recipe.id = "b"; b.recipe.name = "Beta";  b.added = true;
        model.games = {a, b};
        auto ready = [&](StatusKind ka, StatusKind kb, bool autoOn = true)
        {
            model.status["a"].kind = ka; model.status["b"].kind = kb;
            return make_readiness(model, 1000, autoOn, 990);
        };
        check(make_readiness(Model(plat), 1000, true, 0).kind == Ready::None, "no games: no readiness sentence");
        check(ready(StatusKind::InSync, StatusKind::InSync).kind == Ready::Ready, "all up to date: ready");
        model.status["a"].cloud_device = "Switch"; model.status["a"].cloud_time = 900;
        {
            const Readiness r = ready(StatusKind::InSync, StatusKind::InSync);
            check(r.headline.find("Last save") != std::string::npos && r.headline.find("Switch") != std::string::npos, "the banner names where the last save is from");
            check(r.detail.find("1 min ago") != std::string::npos || r.detail.find("min ago") != std::string::npos || r.detail.find("ago") != std::string::npos, "...and when");
            check(r.headline.find("up to date") == std::string::npos, "no all-clear slogan");
        }
        check(ready(StatusKind::InSync, StatusKind::Download).kind == Ready::Catching, "a newer save on Drive: not ready yet");
        check(ready(StatusKind::InSync, StatusKind::Download).headline.find("Beta") != std::string::npos, "...and names the game");
        check(ready(StatusKind::Upload, StatusKind::InSync).kind == Ready::Catching, "unsent changes: still catching up");
        check(ready(StatusKind::Waiting, StatusKind::InSync).headline.find("Alpha") != std::string::npos, "waiting for a running game");
        check(ready(StatusKind::Conflict, StatusKind::Download).kind == Ready::Attention, "a conflict outranks everything");
        check(ready(StatusKind::InSync, StatusKind::Error).kind == Ready::Attention, "an error needs attention");
        check(ready(StatusKind::InSync, StatusKind::InSync, false).kind == Ready::Paused, "paused syncing is said plainly");
        check(ready(StatusKind::InSync, StatusKind::Unknown).kind == Ready::Catching, "not yet checked is not 'safe to play'");
        GameStatus st; st.kind = StatusKind::Download; st.cloud_line = "Drive has a save from Switch, 14 Nov 23:13, 3 files (Crab's tank, level 3)";
        check(game_line(st, 1000).find("from Switch") != std::string::npos, "a row names the device with the newer save");
        st.kind = StatusKind::InSync; st.checked_at = 940;
        check(game_line(st, 1000).find("checked 1 min ago") != std::string::npos, "a row says when it last checked");
    }

    // ---- Carryover's Google login: an rclone.conf copied to the device is the sign-in ----
    {
        auto conf = [](const std::string &token, const std::string &extra) { return "[gdrive]\ntype = drive\ntoken = {\"access_token\":\"a\",\"refresh_token\":\"" + token + "\"}\n" + extra; };
        gss::FakeDrive server;
        gss::MemorySecrets secrets;
        gss::FakeClock clock;
        gss::MemoryFiles files;
        server.refresh_token = "1//main";
        files.put("/d", "rclone.conf", conf("1//main", ""));
        files.put("/d", "settings.json", "{\"deviceId\":\"x\",\"remote\":\"gdrive\",\"remoteRoot\":\"Games/Carryover\"}");
        DriveService svc(server, secrets, clock, files, {"/d/google_client.json"}, {"/d/rclone.conf"});
        std::string problem;
        check(svc.ready(problem), "an rclone.conf alone is enough to set Google Drive up: " + problem);
        check(svc.signed_in() && secrets.values["drive.refresh_token"] == "1//main", "its token is this device's sign-in");
        check(svc.sees_all_files() && svc.login_source().find("gdrive") != std::string::npos && svc.login_note().empty(), "the login is named, and sees every file");

        svc.use_carryover_folder(true);
        auto cloud = svc.open(problem);
        check(cloud && cloud->write("library.json", "{}"), "it can write to Drive with the borrowed token");
        check(server.last_client_id == "202264815644.apps.googleusercontent.com", "the token was renewed by the client that made it (rclone's own)");
        check(!server.find_id(server.find_id("root", "Games"), "Carryover").empty() && server.find_id("root", "SaveSync").empty(), "Carryover's layout lives in the folder Carryover's settings name");
        svc.use_carryover_folder(false);
        cloud = svc.open(problem);
        check(cloud && cloud->write("game/latest.json", "1") && !server.find_id("root", "SaveSync").empty(), "our own layout stays in its own folder");

        svc.sign_out();
        check(!svc.signed_in(), "signing out holds although the file is still there");
        gss::DeviceCode code;
        std::string error;
        check(!svc.begin_sign_in(code, error) && error.find("rclone.conf") != std::string::npos, "the sign-in screen says to copy a new rclone.conf");
        files.put("/d", "rclone.conf", conf("1//newer", ""));
        check(svc.signed_in() && secrets.values["drive.refresh_token"] == "1//newer", "a newer rclone.conf signs in again");

        // a login that cannot see other apps' files is not borrowed; this app's own login is used and the note says why
        files.put("/d", "rclone.conf", conf("1//limited", "scope = drive.file\n"));
        files.put("/d", "google_client.json", "{\"installed\":{\"client_id\":\"own\",\"client_secret\":\"s\"}}");
        check(!svc.sees_all_files() && svc.login_source().find("own") != std::string::npos && svc.login_note().find("cannot see") != std::string::npos, "a limited rclone login falls back to the app's own, with the reason");
        gss::MemoryFiles bare;
        bare.put("/d", "rclone.conf", conf("1//limited", "scope = drive.file\n"));
        DriveService alone(server, secrets, clock, bare, {"/d/google_client.json"}, {"/d/rclone.conf"});
        check(!alone.ready(problem) && problem.find("cannot see") != std::string::npos, "with nothing else to use, the reason is what is shown");
    }

    // ---- controller-only: random key presses ----
    // ---- what the last run found shows at once, marked as being checked again, and is replaced by the fresh look ----
    {
        Rig rig(false);
        rig.disk.put("/data", "status.json", R"({"version":1,"games":{"insaniquarium":{"name":"Insaniquarium Deluxe","state":"in_sync","detail":"In sync.","checked":1000,"cloud":"Drive has a save from Switch, 28 Nov 13:55, 4 files","last_save_device":"Switch","last_save_time":900,"last_save_by_this":false},"nonsense":{"state":"in_sync"},"stardew-valley":{"state":"error","detail":"x"}}})");
        Model m(rig.plat);
        m.load();
        m.remember_status();
        const auto it = m.status.find("insaniquarium");
        check(it != m.status.end() && it->second.kind == StatusKind::InSync && it->second.stale && it->second.cloud_device == "Switch" && it->second.cloud_time == 900, "the last run's state is shown at once, marked as remembered");
        check(m.status.find("stardew-valley") == m.status.end() && m.status.find("nonsense") == m.status.end(), "an error from last time is not shown as if still true, and unknown games are ignored");
        Model empty(rig.plat);
        rig.disk.put("/data", "status.json", "not json");
        empty.load(); empty.remember_status();
        check(empty.status.empty(), "a damaged status file shows nothing");
    }

    // The random walks ran in worker processes started at the top; their checks and failures join ours here.
    for (const pid_t worker : workers)
    {
        int status = 0;
        waitpid(worker, &status, 0);
        if (!WIFEXITED(status)) { check(false, "a walk worker crashed"); continue; }
        int walkChecks = 0, walkFailures = 0;
        if (FILE *f = std::fopen(("/tmp/gss-uitest-walk-" + std::to_string(worker)).c_str(), "r")) { if (std::fscanf(f, "%d %d", &walkChecks, &walkFailures) != 2) { walkChecks = walkFailures = 0; } std::fclose(f); }
        std::remove(("/tmp/gss-uitest-walk-" + std::to_string(worker)).c_str());
        g_checks += walkChecks; g_failures += walkFailures;
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
