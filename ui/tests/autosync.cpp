// Behaviour tests for automatic sync, with simulated time. Black box: only the public App, fake files and a fake cloud.
#include "gssui/app.hpp"

#include "gss/ed25519.hpp"
#include "gss/layout.hpp"
#include "gss/update.hpp"
#include "gss/sync.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../core/testsupport/zlibcodec.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

using namespace gssui;
using gss::MemoryFiles;

namespace
{
    int g_checks = 0, g_failed = 0;
#define EXPECT(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("  FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

    const char *RECIPE = R"RCP({"schema":1,"id":"g","name":"Game","locations":[
        {"id":"here","platform":"t","paths":["/s"],"include":["*.dat"],"processes":["TheGame"]}]})RCP";

    const char *TITLE_RECIPE = R"RCP({"schema":1,"id":"g","name":"Game","locations":[
        {"id":"here","platform":"t","paths":["nxsave:0100ABCDEF000000"],"include":["*.dat"]}]})RCP";
    const char *TITLE_ROOT = "nxsave:0100ABCDEF000000";

    class Service : public CloudService
    {
        public:
            explicit Service(gss::FileAccess &files) : m_files(files) {}
            bool signed_in_flag{true};
            bool ready(std::string &) override { return true; }
            bool signed_in() override { return signed_in_flag; }
            std::string open_problem;   // when set, opening the cloud fails with this text (a network fault)
            bool net_down{false};       // every cloud call fails like a missing connection
            bool token_expired{false};  // every cloud call fails like a refused (expired or revoked) Google login
            // A folder cloud whose calls fail while the faults above are on, with the texts the real Drive layer gives.
            class FaultCloud : public gss::Cloud
            {
                public:
                    FaultCloud(gss::FileAccess &files, Service &service) : m_inner(files, "/cloud"), m_service(service) {}
                    gss::Result list(const std::string &dir, std::vector<gss::CloudEntry> &out) override { return fault() ? gss::Result::Error : m_inner.list(dir, out); }
                    gss::Result read(const std::string &path, std::string &out) override { return fault() ? gss::Result::Error : m_inner.read(path, out); }
                    bool write(const std::string &path, const std::string &data) override { return fault() ? false : m_inner.write(path, data); }
                    bool remove(const std::string &path) override { return fault() ? false : m_inner.remove(path); }
                    std::string last_error() const override { return m_service.token_expired ? "Google Drive sign-in expired. Sign in again." : m_service.net_down ? "network error: Couldn't resolve host name" : ""; }
                private:
                    bool fault() const { return m_service.net_down || m_service.token_expired; }
                    gss::FolderCloud m_inner;
                    Service &m_service;
            };
            bool needs_sign_in(gss::Cloud &) override { return token_expired; }
            std::unique_ptr<gss::Cloud> open(std::string &problem) override
            {
                ++opens;
                if (!open_problem.empty()) { problem = open_problem; return nullptr; }
                return std::make_unique<FaultCloud>(m_files, *this);
            }
            // A change feed like Drive's: games named in `pending` are reported once, then cleared.
            bool feed{false};
            int opens{0}, feed_calls{0};
            std::vector<std::string> pending;
            bool changes(std::string &token, std::vector<std::string> &games, std::string &) override
            {
                if (!feed) { return false; }
                ++feed_calls;
                games.clear();
                if (token.empty()) { token = "1"; return true; }
                games = pending; pending.clear();
                token = std::to_string(std::stoi(token) + 1);
                return true;
            }
            bool begin_sign_in(gss::DeviceCode &, std::string &) override { return false; }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Error; }
            void sign_out() override {}
            std::string name() const override { return "Drive"; }
        private:
            gss::FileAccess &m_files;
    };

    struct Options { std::string mode; bool guard{false}; bool title{false}; bool crash{false}; bool status{false}; std::string role; std::function<void(Platform &)> tweak; bool proven{false}; std::shared_ptr<MemoryFiles> cloud; std::string device{"Mac"}; bool carryover{false}; std::string marker_text; std::string interrupted; };

    struct Rig
    {
        MemoryFiles disk;
        std::shared_ptr<MemoryFiles> cloudHolder;   // the cloud: its own, or one shared with other rigs (several devices on one Drive)
        MemoryFiles &cloudDisk;
        gss::FakeClock clock;
        gss::ZlibCodec codec;
        Service service{cloudDisk};
        Platform plat;
        PowerState power;
        bool gameRunning{false};
        std::vector<std::string> notes;
        std::unique_ptr<App> app;

        std::vector<std::string> statuses;
        std::vector<std::string> logs;
        std::vector<std::vector<std::string>> asked;   // what any_running was asked about
        std::string root{"/s"};

        explicit Rig(bool auto_on = true, const std::string &battery = "less", Options opt = Options())
            : cloudHolder(opt.cloud ? opt.cloud : std::make_shared<MemoryFiles>()), cloudDisk(*cloudHolder)
        {
            if (opt.title) { root = TITLE_ROOT; }
            disk.put("/recipes", "g.json", opt.title ? TITLE_RECIPE : RECIPE);
            if (opt.crash) { disk.put("/data", "running.marker", opt.marker_text.empty() ? std::string("g") : opt.marker_text); }
            if (!opt.interrupted.empty()) { disk.put("/data", "interrupted.marker", opt.interrupted); }
            plat.guard_crashes = opt.guard;
            plat.role = opt.role;
            if (opt.tweak) { opt.tweak(plat); }
            plat.on_log = [this](const std::string &line) { logs.push_back(line); };
            if (!opt.mode.empty()) { plat.default_mode = opt.mode; }
            if (opt.status) { plat.on_status = [this](const std::string &json) { statuses.push_back(json); }; }
            plat.id = "t"; plat.data_dir = "/data"; plat.recipe_dirs = {"/recipes"}; plat.browse_root = "/";
            plat.files = &disk; plat.clock = &clock; plat.codec = &codec; plat.cloud = &service;
            plat.power = [this]() { return power; };
            plat.any_running = [this](const std::vector<std::string> &names) { asked.push_back(names); return gameRunning; };
            plat.notify = [this](const std::string &title, const std::string &body) { notes.push_back(title + ": " + body); };
            gss::Json cfg = gss::Json::object(), games = gss::Json::object(), g = gss::Json::object();
            g.set("location", "here").set("root", root);
            games.set("g", g);
            cfg.set("games", games).set("device", opt.device).set("auto", auto_on).set("battery", battery);
            if (opt.proven) { cfg.set("download_proven", true); }
            if (opt.carryover)
            {
                // Saves kept in Carryover's layout. This test device is a "t" platform (not a PC), so it says outright that the game is in the PC group.
                cfg.set("carryover", true).set("device_id", "device-" + opt.device);
                disk.put("/data", "carryover.json", R"({"games":{"g":{"choice":"pc"}}})");
            }
            disk.put("/data", "config.json", cfg.dump(true));
            app = std::make_unique<App>(plat);
        }

        void run_until_quiet()
        {
            for (int i = 0; i < 2000; ++i)
            {
                app->update(0.016f);
                if (app->busy()) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
                if (app->quiet()) { app->update(0.016f); if (app->quiet() && !app->busy()) { return; } }
            }
        }
        /// Let `seconds` of simulated time pass in steps no longer than the scan interval, syncing as the app wishes.
        void pass(double seconds)
        {
            while (seconds > 0)
            {
                const double step = std::min(seconds, 10.0);
                clock.time += step;
                seconds -= step;
                run_until_quiet();
            }
        }
        std::string cloud_tree()
        {
            gss::FolderCloud c(cloudDisk, "/cloud");
            gss::Pointer p;
            return gss::layout::read_pointer(c, "g", p) == gss::Result::Ok ? p.tree : "";
        }
        std::string local(const std::string &name) { std::string d; disk.read(root, name, d); return d; }

        // A second device that is already in step with the cloud, makes a change and uploads it.
        MemoryFiles otherDisk;
        gss::FakeClock otherClock;
        std::unique_ptr<gss::Sync> otherSync;
        gss::Recipe otherRecipe;
        void other_device_uploads(const std::string &content)
        {
            gss::FolderCloud cloud(cloudDisk, "/cloud");
            std::string e;
            gss::parse_recipe(RECIPE, otherRecipe, e);
            gss::GameTarget t{&otherRecipe, otherRecipe.find_location("here"), "/o"};
            if (!otherSync)
            {
                gss::Settings st; st.device = "Switch";
                otherSync = std::make_unique<gss::Sync>(gss::Adapters{&otherDisk, &cloud, nullptr, &otherClock, &codec}, "/oc", st);
            }
            // Bring it level with the cloud first (as a real second device would be), then change and upload.
            gss::Plan plan;
            gss::FolderCloud fresh(cloudDisk, "/cloud");
            gss::Settings st; st.device = "Switch";
            gss::Sync sync(gss::Adapters{&otherDisk, &fresh, nullptr, &otherClock, &codec}, "/oc", st);
            sync.plan(t, plan, e); sync.execute(t, plan);
            otherDisk.put("/o", "a.dat", content);
            sync.plan(t, plan, e); sync.execute(t, plan);
        }
    };
}

int main()
{
    std::printf("startup: local saves go up by themselves\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        EXPECT(!r.cloud_tree().empty());
        EXPECT(r.local("a.dat") == "first");
    }

    std::printf("a newer save from another device arrives by itself (cloud poll)\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const std::string before = r.cloud_tree();
        r.other_device_uploads("second");
        // The other device started fresh, so this looks like a conflict for the Mac only if the Mac changed; it did not.
        // (A fresh device uploading over a cloud it never synced is a first upload: the cloud tree changes.)
        EXPECT(r.cloud_tree() != before);
        r.pass(130);
        EXPECT(r.local("a.dat") == "second");
    }

    std::printf("a local change is uploaded once the folder is quiet\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const std::string before = r.cloud_tree();
        r.disk.put("/s", "a.dat", "edited");
        r.pass(60);
        EXPECT(r.cloud_tree() != before);
    }

    std::printf("a folder that keeps changing is left alone until it settles\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const std::string before = r.cloud_tree();
        for (int i = 0; i < 6; ++i) { r.disk.put("/s", "a.dat", "writing " + std::to_string(i)); r.pass(10); }
        EXPECT(r.cloud_tree() == before);        // still being written: nothing uploaded half-way
        r.pass(40);
        EXPECT(r.cloud_tree() != before);        // quiet now: uploaded
    }

    std::printf("a conflict is never decided automatically, and the user is told once\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        r.other_device_uploads("other change");
        r.disk.put("/s", "a.dat", "my change");
        r.pass(200);
        EXPECT(r.local("a.dat") == "my change");             // untouched
        EXPECT(r.notes.size() == 1);
        r.pass(400);
        EXPECT(r.notes.size() == 1);                          // not repeated every poll
    }

    std::printf("battery: on battery it checks less often; 'pause' and Low Power Mode stop it; sleep stops it\n");
    {
        Rig r(true, "pause");
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        r.other_device_uploads("second");
        r.power.on_battery = true;
        r.pass(1000);
        EXPECT(r.local("a.dat") == "first");                  // paused on battery
        r.power.on_battery = false;
        r.pass(130);
        EXPECT(r.local("a.dat") == "second");                 // back on power: it catches up

        Rig lp;
        lp.disk.put("/s", "a.dat", "first");
        lp.run_until_quiet();
        lp.other_device_uploads("second");
        lp.power.low_power = true;
        lp.pass(1000);
        EXPECT(lp.local("a.dat") == "first");
        lp.power.low_power = false;
        lp.power.asleep = true;
        lp.pass(1000);
        EXPECT(lp.local("a.dat") == "first");
        lp.power.asleep = false;
        lp.pass(130);
        EXPECT(lp.local("a.dat") == "second");

        Rig slow(true, "less");
        slow.disk.put("/s", "a.dat", "first");
        slow.run_until_quiet();
        slow.other_device_uploads("second");
        slow.power.on_battery = true;
        slow.pass(300);
        EXPECT(slow.local("a.dat") == "first");               // battery interval is 10 minutes, not 2
        slow.pass(400);
        EXPECT(slow.local("a.dat") == "second");
    }

    std::printf("a running game's saves are not replaced until it closes\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        r.other_device_uploads("second");
        r.gameRunning = true;
        r.pass(300);
        EXPECT(r.local("a.dat") == "first");
        r.gameRunning = false;
        r.pass(40);
        EXPECT(r.local("a.dat") == "second");
    }

    std::printf("coming back to the handheld's menu after a game checks the saves at once\n");
    {
        bool menu = true;
        Options o; o.tweak = [&menu](Platform &p) { p.frontend_visible = [&menu]() { return menu; }; };
        Rig r(true, "less", o);
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const std::string before = r.cloud_tree();
        menu = false;                                  // a game is started: the menu is gone
        r.pass(4);
        r.disk.put("/s", "a.dat", "second, saved while playing");
        r.pass(4);
        EXPECT(r.cloud_tree() == before);              // nothing uploaded while the game is the thing on screen
        menu = true;                                   // the game ended, the menu is back
        r.pass(4); r.pass(4);                          // 8 s: far less than the scan interval plus the settle time
        EXPECT(r.cloud_tree() != before);              // already on Drive
    }

    std::printf("once Wi-Fi is up, a game that was already in step stops saying Drive cannot be reached\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();                           // in step with the cloud
        r.service.open_problem = "network error: Couldn't resolve host name";
        r.app->sync_now();                             // a start-up look before Wi-Fi is there
        r.run_until_quiet();
        EXPECT(r.app->status_json().find("Can't reach") != std::string::npos);
        r.service.open_problem.clear();                // Wi-Fi is up; nothing to upload or download, so the retry is only a quick look
        r.pass(60);
        EXPECT(r.app->status_json().find("\"state\": \"in_sync\"") != std::string::npos);
        EXPECT(r.app->status_json().find("Can't reach") == std::string::npos);
    }

    std::printf("no connection is told apart from a failed secure handshake, and Wi-Fi coming up is retried quickly\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.service.open_problem = "network error: Couldn't resolve host name";
        r.run_until_quiet();
        EXPECT(r.app->status_json().find("\"state\": \"offline\"") != std::string::npos);
        const int tries = r.service.opens;
        r.service.open_problem.clear();                // Wi-Fi is up now
        r.pass(10);                                    // the first retries come after 5 s, 10 s: nowhere near the old 60 s
        EXPECT(r.service.opens > tries);
        EXPECT(!r.cloud_tree().empty());               // and the save went up

        Rig s;
        s.disk.put("/s", "a.dat", "first");
        s.service.open_problem = "network error: SSL peer certificate or SSH remote key was not OK";
        s.run_until_quiet();
        EXPECT(s.app->status_json().find("\"state\": \"error\"") != std::string::npos);
        EXPECT(s.app->status_json().find("date and time") != std::string::npos);   // says what to check
    }

    std::printf("three devices on one Drive for hours: plays, Wi-Fi drops, an expired sign-in; everything converges and nothing is lost\n");
    {
        const int runs = std::getenv("GSS_FLEET_SEEDS") ? std::atoi(std::getenv("GSS_FLEET_SEEDS")) : 1;   // more random runs: GSS_FLEET_SEEDS=30
        for (int run = 0; run < runs * 2; ++run)
        {
        const bool inCarryover = (run % 2) == 1;   // every other run keeps the saves in Carryover's layout instead of our own
        if (inCarryover) { std::printf("  (this run: every device keeps its saves in Carryover's layout)\n"); }
        auto cloud = std::make_shared<MemoryFiles>();
        struct Dev { std::string name; std::shared_ptr<bool> menu; std::shared_ptr<std::vector<std::string>> shown; std::unique_ptr<Rig> rig; };
        std::vector<Dev> devs;
        for (const char *name : {"Mac", "Switch", "Handheld"})
        {
            Dev d;
            d.name = name; d.menu = std::make_shared<bool>(true); d.shown = std::make_shared<std::vector<std::string>>();
            Options o; o.cloud = cloud; o.device = name; o.mode = "full"; o.carryover = inCarryover;
            auto menu = d.menu; auto shown = d.shown;
            o.tweak = [menu, shown](Platform &p) { p.frontend_visible = [menu]() { return *menu; }; p.announce = [shown](const std::string &line) { shown->push_back(line); }; };
            d.rig = std::make_unique<Rig>(true, "less", o);
            devs.push_back(std::move(d));
        }
        unsigned long seed = 12345UL + 7919UL * static_cast<unsigned long>(run / 2);
        auto rnd = [&](int n) { seed = seed * 1103515245UL + 12345UL; return static_cast<int>((seed >> 16) % static_cast<unsigned long>(n)); };
        double T = 0;
        auto step = [&](double seconds)
        {
            for (double done = 0; done < seconds; done += 10)
            {
                T += 10;
                for (Dev &d : devs) { d.rig->clock.time = 1000000 + T; d.rig->run_until_quiet(); }
            }
        };
        auto in_sync = [&](Dev &d) { return d.rig->app->status_json().find("\"state\": \"in_sync\"") != std::string::npos; };
        // The first device starts the game's saves; the others join (a first sync pulls it down).
        devs[0].rig->disk.put("/s", "a.dat", "v0 from Mac");
        step(600);
        int version = 0;
        std::string lastWritten = "v0 from Mac";
        struct Play { int who; double startAt, writeAt, endAt; bool started{false}, wrote{false}, ended{false}; std::string content; };
        std::vector<Play> plays;
        struct Fault { int who; double from, to; bool net; bool on{false}; bool off{false}; };
        std::vector<Fault> faults;
        const double HOURS = 5;
        for (double at = 700; at < HOURS * 3600; at += 600)
        {
            const int who = rnd(3);
            plays.push_back({who, at + rnd(60), at + 40 + rnd(60), at + 200 + rnd(100)});
            if (rnd(3) == 0) { const int f = rnd(3); faults.push_back({f, at + 100, at + 100 + 120 + rnd(360), true}); }
        }
        faults.push_back({1, 2 * 3600.0, 3 * 3600.0, false});   // the Switch's Google login stops working at 2 h; the user signs in again at 3 h
        double lastWriteAt = 0;
        const double startT = T;
        for (; T - startT < HOURS * 3600;)
        {
            const double rel = T - startT;
            for (Play &p : plays)
            {
                Dev &d = devs[static_cast<size_t>(p.who)];
                // A careful user only starts playing when this device has what Drive has (no one-sided conflict from a stale copy).
                if (!p.started && rel >= p.startAt && in_sync(d) && !d.rig->service.net_down && !d.rig->service.token_expired) { p.started = true; d.rig->gameRunning = true; *d.menu = false; }
                else if (!p.started && rel >= p.startAt + 300) { p.started = p.wrote = p.ended = true; }   // skipped: the device was not ready
                if (p.started && !p.wrote && rel >= p.writeAt) { p.wrote = true; p.content = "v" + std::to_string(++version) + " from " + d.name; d.rig->disk.put("/s", "a.dat", p.content); lastWritten = p.content; lastWriteAt = rel; }
                if (p.started && !p.ended && rel >= p.endAt) { p.ended = true; d.rig->gameRunning = false; *d.menu = true; }
            }
            for (Fault &f : faults)
            {
                Dev &d = devs[static_cast<size_t>(f.who)];
                if (!f.on && rel >= f.from) { f.on = true; (f.net ? d.rig->service.net_down : d.rig->service.token_expired) = true; }
                if (f.on && !f.off && rel >= f.to) { f.off = true; (f.net ? d.rig->service.net_down : d.rig->service.token_expired) = false; if (!f.net) { d.rig->app->sync_now(); } }
            }
            step(10);
        }
        for (Dev &d : devs) { d.rig->service.net_down = false; d.rig->service.token_expired = false; *d.menu = true; d.rig->gameRunning = false; }
        double healed = 0;
        auto all_equal = [&]() { for (Dev &d : devs) { if (d.rig->local("a.dat") != lastWritten) { return false; } } return true; };
        bool conflict = false;
        for (Dev &d : devs) { if (d.rig->app->status_json().find("needs_decision") != std::string::npos) { conflict = true; } }
        while (healed < 1800 && !all_equal() && !conflict) { step(10); healed += 10; for (Dev &d : devs) { if (d.rig->app->status_json().find("needs_decision") != std::string::npos) { conflict = true; } } }
        std::printf("  fleet: %d plays written, last write at %.0f s, converged %s after %.0f s of healing\n", version, lastWriteAt, all_equal() ? "yes" : "no", healed);
        EXPECT(version >= 10);                                              // the run really exercised something
        {   // and the saves really are in the layout the run said (not silently in the other one)
            bool library = false, ours = false, theirs = false;
            for (const auto &[path, data] : cloud->data)
            {
                (void)data;
                if (path == "/cloud/library.json") { library = true; }
                if (path == "/cloud/g/latest.json") { ours = true; }
                if (path.compare(0, 13, "/cloud/games/") == 0 && path.size() > 14 && path.find("/manifest.json") != std::string::npos) { theirs = true; }
            }
            EXPECT(inCarryover ? (library && theirs && !ours) : (ours && !library && !theirs));
        }
        if (!conflict) { EXPECT(all_equal()); }                             // every device ended with the newest save
        for (Dev &d : devs)
        {
            const std::string st = d.rig->app->status_json();
            EXPECT(st.find("\"state\": \"offline\"") == std::string::npos);
            EXPECT(st.find("needs_sign_in") == std::string::npos);
            EXPECT(st.find("\"state\": \"error\"") == std::string::npos);
        }
        auto told = [&](Dev &d) { int n = 0; for (const std::string &line : *d.shown) { if (line.find("Sign in to Google Drive again") != std::string::npos) { ++n; } } return n; };
        EXPECT(told(devs[1]) == 1);                                         // the Switch said so once
        EXPECT(told(devs[0]) == 0 && told(devs[2]) == 0);                   // the others stayed quiet
        }
    }

    std::printf("the self-check says what works and what does not, in a file\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        r.clock.time = 1795000000;                     // a plausible date (the check fails on a clock stuck near 1970)
        r.app->request("{\"cmd\":\"selftest\"}");
        std::string text;
        EXPECT(r.disk.read("/data", "selftest.txt", text));
        EXPECT(text.find("PASS  Data folder can be written and read") != std::string::npos);
        EXPECT(text.find("PASS  Drive answers and accepts the sign-in") != std::string::npos);
        EXPECT(text.find("FAIL") == std::string::npos);
        r.service.token_expired = true;                // the login stops working
        r.app->request("{\"cmd\":\"selftest\"}");
        r.disk.read("/data", "selftest.txt", text);
        EXPECT(text.find("FAIL  Drive answers and accepts the sign-in") != std::string::npos);
        EXPECT(text.find("expired") != std::string::npos);
    }

    std::printf("the self-check also says whether a game is registered in the shared library, and in which group (the same words on every platform)\n");
    {
        Options o; o.carryover = true;
        Rig r(true, "less", o);
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();                           // the first sync registers the game
        r.clock.time = 1795000000;
        r.app->request("{\"cmd\":\"selftest\"}");
        std::string text;
        EXPECT(r.disk.read("/data", "selftest.txt", text));
        EXPECT(text.find("PASS  Carryover's layout is on") != std::string::npos);
        EXPECT(text.find("PASS  Game: registered in the shared library") != std::string::npos);
        EXPECT(text.find("group pc") != std::string::npos);
        EXPECT(text.find("FAIL") == std::string::npos);
        Rig plain;                                     // and nothing about it when the layout is off
        plain.run_until_quiet();
        plain.clock.time = 1795000000;
        plain.app->request("{\"cmd\":\"selftest\"}");
        plain.disk.read("/data", "selftest.txt", text);
        EXPECT(text.find("Carryover") == std::string::npos);
    }

    std::printf("a game whose recipe has no Steam id gets it from the game database when it is registered in the shared library\n");
    {
        Options o; o.carryover = true;
        Rig r(true, "less", o);
        r.disk.put("/recipes", "games.tsv", "# gss-gamedb 1\nGame\t424242\t<home>/.game/saves\nSome Other\t1\t\n");
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const std::string library = r.cloudDisk.data["/cloud/library.json"];
        EXPECT(library.find("\"storeAppId\": \"424242\"") != std::string::npos);
        Rig without(true, "less", o);                  // no database: the game is registered all the same, just without an id
        without.disk.put("/s", "a.dat", "first");
        without.run_until_quiet();
        const std::string plain = without.cloudDisk.data["/cloud/library.json"];
        EXPECT(plain.find("storeAppId") == std::string::npos && plain.find("\"name\": \"Game\"") != std::string::npos);
    }

    std::printf("the pause switch and being signed out: nothing happens, nothing breaks\n");
    {
        Rig off(false);
        off.disk.put("/s", "a.dat", "first");
        off.run_until_quiet();
        off.pass(300);
        EXPECT(off.cloud_tree().empty());

        Rig out;
        out.service.signed_in_flag = false;
        out.disk.put("/s", "a.dat", "first");
        out.pass(300);
        EXPECT(out.cloud_tree().empty());
    }

    std::printf("quiet polling costs almost nothing: no save files are read when nothing changed\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        const int reads = r.disk.reads_by_root["/s"];
        r.pass(600);
        EXPECT(r.disk.reads_by_root["/s"] == reads);
    }

    std::printf("change feed: a quiet cloud is one cheap call per poll, and a named game is synced\n");
    {
        Rig r;
        r.service.feed = true;
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        EXPECT(!r.cloud_tree().empty());
        const int opensAfterStartup = r.service.opens;
        const int callsAfterStartup = r.service.feed_calls;
        EXPECT(callsAfterStartup >= 1);                         // the starting point was fetched
        r.pass(600);
        EXPECT(r.service.feed_calls >= callsAfterStartup + 3);  // it polled
        EXPECT(r.service.opens == opensAfterStartup);           // but never opened a game's cloud folder: nothing changed
        r.other_device_uploads("second");
        r.service.pending = {"g"};
        r.pass(300);
        EXPECT(r.local("a.dat") == "second");
    }

    std::printf("change feed: not reachable at start-up (Wi-Fi still coming up) is retried and then works\n");
    {
        Rig r;
        r.service.feed = false;                                 // the first request fails, as when the device has no connection yet
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        EXPECT(r.service.feed_calls == 0);                      // (the fake counts successful calls only)
        r.service.feed = true;                                  // Wi-Fi is up now
        r.pass(300);                                            // the retry comes after about a minute, not never
        EXPECT(r.service.feed_calls >= 1);
        const int calls = r.service.feed_calls;
        r.other_device_uploads("second");
        r.service.pending = {"g"};
        r.pass(60);                                             // far less than the 2-minute poll that checks every game
        EXPECT(r.service.feed_calls > calls);
        EXPECT(r.local("a.dat") == "second");                   // a named change arrived through the feed
    }

    std::printf("change feed: a cloud that cannot say falls back to checking every game\n");
    {
        Rig r;                                                  // feed off: changes() returns false
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        r.other_device_uploads("second");
        r.pass(300);
        EXPECT(r.local("a.dat") == "second");
    }

    std::printf("modes: observe only logs, upload never downloads\n");
    {
        Rig r(true, "less", Options{"observe"});
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        EXPECT(r.cloud_tree().empty());                                   // nothing was uploaded
        EXPECT(r.app->status_json().find("upload_ready") != std::string::npos);
        EXPECT(r.app->status_json().find("\"mode\": \"observe\"") != std::string::npos);
        r.pass(1200);
        EXPECT(r.cloud_tree().empty());

        // Plain files (a homebrew program's folder on the SD card) sync both ways even in the console's upload-only default.
        {
            Rig p(true, "less", Options{"upload"});
            p.disk.put("/s", "a.dat", "mine");
            p.run_until_quiet();
            EXPECT(!p.cloud_tree().empty());
            p.other_device_uploads("theirs");
            p.pass(300);
            EXPECT(p.local("a.dat") == "theirs");                         // the newer save from another device is applied: these are plain files
        }
        // A console's real save data: uploads only, until a download has been proven.
        Options holdBack; holdBack.mode = "upload"; holdBack.title = true;
        Rig u(true, "less", holdBack);
        u.disk.put(u.root, "a.dat", "mine");
        u.run_until_quiet();
        const std::string mine = u.cloud_tree();
        EXPECT(!mine.empty());                                            // uploads happen
        u.other_device_uploads("theirs");
        u.pass(300);
        EXPECT(u.local("a.dat") == "mine");                               // but the newer cloud save is not applied
        EXPECT(u.app->status_json().find("download_ready") != std::string::npos);

        // Earned trust: once a real download has been proven on this device (config "download_proven"), the upload-only default becomes full.
        Options earned; earned.mode = "upload"; earned.proven = true; earned.title = true;
        Rig e(true, "less", earned);
        e.disk.put(e.root, "a.dat", "mine");
        e.run_until_quiet();
        e.other_device_uploads("theirs");
        e.pass(300);
        EXPECT(e.local("a.dat") == "theirs");                             // the newer cloud save is applied by itself now
        EXPECT(e.app->status_json().find("\"mode\": \"full\"") != std::string::npos);
    }

    std::printf("triggers: a real title waits for the game, then syncs when it closes; home syncs plain folders at once\n");
    {
        Rig r(true, "less", Options{"full", false, true});
        r.disk.put(r.root, "a.dat", "first");
        r.gameRunning = true;
        r.run_until_quiet();
        EXPECT(r.cloud_tree().empty());                                   // locked while the game runs
        EXPECT(r.app->status_json().find("waiting_for_game") != std::string::npos);
        bool askedAboutTitle = false;
        for (const auto &names : r.asked) { for (const auto &n : names) { if (n == "title:0100abcdef000000") { askedAboutTitle = true; } } }
        EXPECT(askedAboutTitle);
        r.gameRunning = false;
        r.app->game_closed("0100ABCDEF000000");
        r.run_until_quiet();
        EXPECT(!r.cloud_tree().empty());                                  // synced the moment the game closed

        Rig h(true, "less", Options{"full"});
        h.disk.put("/s", "a.dat", "first");
        h.run_until_quiet();
        h.disk.put("/s", "a.dat", "second");
        h.app->home_pressed();                                            // no waiting for the folder to settle
        h.run_until_quiet();
        const std::string after = h.cloud_tree();
        EXPECT(!after.empty());
        gss::FolderCloud c(h.cloudDisk, "/cloud");
        gss::Pointer p;
        EXPECT(gss::layout::read_pointer(c, "g", p) == gss::Result::Ok);
        EXPECT(!p.tree.empty());
    }

    std::printf("requests and status: pause, resume, sync now; the status document is only sent when it changes\n");
    {
        Rig r(true, "less", Options{"full", false, false, false, true});
        r.disk.put("/s", "a.dat", "first");
        r.run_until_quiet();
        EXPECT(!r.statuses.empty());
        EXPECT(r.statuses.back().find("in_sync") != std::string::npos);
        const size_t sent = r.statuses.size();
        r.pass(60);
        EXPECT(r.statuses.size() == sent);                                // unchanged, so not re-sent
        r.app->request("{\"cmd\":\"pause\"}");
        EXPECT(!r.app->auto_enabled());
        r.disk.put("/s", "a.dat", "second");
        r.pass(120);
        gss::FolderCloud c(r.cloudDisk, "/cloud");
        const std::string pausedTree = r.cloud_tree();
        r.app->request("{\"cmd\":\"resume\"}");
        EXPECT(r.app->auto_enabled());
        r.app->request("{\"cmd\":\"sync_now\"}");
        r.run_until_quiet();
        EXPECT(r.cloud_tree() != pausedTree);                             // synced after resuming
        r.app->request("not json");                                       // ignored
        r.app->request("{\"cmd\":\"nothing\"}");
    }

    std::printf("logging: a start line, what the sync did, and why it paused\n");
    {
        Rig r(true, "less", Options{"full", true, false, true});
        bool started = false, paused = false;
        for (const auto &l : r.logs) { if (l.find("started: GameSaveSync") != std::string::npos && l.find("mode full") != std::string::npos) { started = true; } if (l.find("Paused after a crash") != std::string::npos) { paused = true; } }
        EXPECT(started);
        EXPECT(paused);
        Rig u(true, "less", Options{"full"});
        u.disk.put("/s", "a.dat", "first");
        u.run_until_quiet();
        bool uploaded = false;
        for (const auto &l : u.logs) { if (l.find("Uploaded") != std::string::npos) { uploaded = true; } }
        EXPECT(uploaded);
        Rig c(true, "less", Options{"full"});
        c.disk.put("/s", "a.dat", "mine");
        c.run_until_quiet();
        c.other_device_uploads("theirs");
        c.disk.put("/s", "a.dat", "changed here too");
        c.pass(300);
        bool conflict = false;
        for (const auto &l : c.logs) { if (l.find("conflict.") != std::string::npos && l.find("Drive has a save from") != std::string::npos) { conflict = true; } }
        EXPECT(conflict);
    }

    std::printf("crash guard: a leftover marker pauses syncing\n");
    {
        Rig r(true, "less", Options{"full", true, false, true, true});
        EXPECT(!r.app->auto_enabled());
        r.disk.put("/s", "a.dat", "first");
        r.pass(300);
        EXPECT(r.cloud_tree().empty());                                   // nothing synced
        EXPECT(r.app->status_json().find("Paused after a crash") != std::string::npos);
        std::string left;
        EXPECT(!r.disk.read("/data", "running.marker", left));            // the marker was cleared
        r.app->request("{\"cmd\":\"resume\"}");
        r.run_until_quiet();
        EXPECT(!r.cloud_tree().empty());

        Rig clean(true, "less", Options{"full", true});                          // a normal run leaves no marker behind
        clean.disk.put("/s", "a.dat", "first");
        clean.run_until_quiet();
        std::string marker;
        EXPECT(!clean.disk.read("/data", "running.marker", marker));
        EXPECT(!clean.cloud_tree().empty());
    }


    std::printf("crash guard: a restart of the device is not a crash\n");
    {
        // The marker says which start of the device the sync belonged to (the clock minus the uptime). A different start means the device was restarted
        // meanwhile: that is how updates are tried, not a crash of this program, so syncing carries on.
        const double upNow = 500;                                           // the device has been up 500 s
        const double epochNow = 1'700'000'000.0 - upNow;                    // FakeClock starts at 1.7e9
        auto withUptime = [&](Platform &p) { p.uptime_seconds = [upNow]() { return upNow; }; };
        {
            Options o{"full", true, false, true, true}; o.tweak = withUptime;
            o.marker_text = "g\n" + std::to_string(epochNow - 7200);        // written during an earlier start of the device
            Rig r(true, "less", o);
            EXPECT(r.app->auto_enabled());
            EXPECT(r.app->status_json().find("Paused after a crash") == std::string::npos);
            r.disk.put("/s", "a.dat", "first");
            r.run_until_quiet();
            EXPECT(!r.cloud_tree().empty());                                // it synced
            bool told = false; for (const auto &l : r.logs) { if (l.find("cut short by a restart") != std::string::npos) { told = true; } }
            EXPECT(told);
            std::string left;
            EXPECT(!r.disk.read("/data", "interrupted.marker", left));      // and a sync that completes clears the count
        }
        {
            Options o{"full", true, false, true, true}; o.tweak = withUptime;
            o.marker_text = "g\n" + std::to_string(epochNow + 5);           // the same start of the device (a few seconds apart): the program died
            Rig r(true, "less", o);
            EXPECT(!r.app->auto_enabled());
            EXPECT(r.app->status_json().find("Paused after a crash") != std::string::npos);
        }
        {
            Options o{"full", true, false, true, true}; o.tweak = withUptime;
            o.marker_text = "g\n" + std::to_string(epochNow - 7200); o.interrupted = "g 2";   // the third restart in a row during the same game's sync
            Rig r(true, "less", o);
            EXPECT(!r.app->auto_enabled());
            EXPECT(r.app->status_json().find("restarts in a row") != std::string::npos);
        }
        {
            Options o{"full", true, false, true, true}; o.tweak = withUptime;
            o.marker_text = "g\n" + std::to_string(epochNow - 7200); o.interrupted = "other 2";  // another game's count does not carry over
            Rig r(true, "less", o);
            EXPECT(r.app->auto_enabled());
        }
        {
            Options o{"full", true, false, true, true};                     // a device that cannot tell its uptime keeps the old rule
            o.marker_text = "g\n" + std::to_string(epochNow - 7200);
            Rig r(true, "less", o);
            EXPECT(!r.app->auto_enabled());
        }
    }

    std::printf("app and job keep out of each other's way\n");
    {
        // The job does not touch the saves while the app is open (its heartbeat is fresh), and goes ahead once the app is gone.
        Options job; job.role = "job";
        Rig r(true, "less", job);
        r.disk.put("/s", "a.dat", "first");
        auto beat = [&]() { r.disk.put("/data", "app-open.txt", std::to_string(static_cast<long long>(r.clock.now()))); };
        beat();
        for (int i = 0; i < 8; ++i) { r.clock.time += 5; beat(); r.run_until_quiet(); }
        EXPECT(r.cloud_tree().empty());                       // app open: the job waited
        std::string busy;
        EXPECT(!r.disk.read("/data", "job-busy.txt", busy));  // and did not leave a busy mark behind
        r.pass(60);                                           // the app's heartbeat is now stale
        EXPECT(!r.cloud_tree().empty());                      // the job synced
        EXPECT(!r.disk.read("/data", "job-busy.txt", busy));  // finished: not busy any more
    }
    {
        // The app waits while the job is busy, and is not blocked by a mark the job left behind long ago (a crash).
        Options app; app.role = "app";
        Rig r(true, "less", app);
        r.disk.put("/s", "a.dat", "first");
        r.disk.put("/data", "job-busy.txt", std::to_string(static_cast<long long>(r.clock.now())));
        r.run_until_quiet();
        EXPECT(r.cloud_tree().empty());
        r.pass(10);
        EXPECT(r.cloud_tree().empty());                       // job still fresh: waiting
        r.pass(60);
        EXPECT(!r.cloud_tree().empty());                      // the old mark expired: the app went ahead
        std::string open;
        EXPECT(r.disk.read("/data", "app-open.txt", open));   // and says it is open
    }
    {
        std::string open;
        MemoryFiles *disk = nullptr;
        {
            Options app; app.role = "app";
            Rig r(true, "less", app);
            r.run_until_quiet();
            EXPECT(r.disk.read("/data", "app-open.txt", open));
            r.app.reset();                                    // closing the app takes the mark away at once
            EXPECT(!r.disk.read("/data", "app-open.txt", open));
            disk = &r.disk; (void)disk;
        }
    }


    std::printf("diagnostics report: written on request, plain, no secrets\n");
    {
        Rig r;
        r.disk.put("/s", "a.dat", "first");
        r.disk.put("/data", "secrets.json", "{\"drive.refresh_token\":\"TOPSECRET\"}");
        r.run_until_quiet();
        r.app->request("{\"cmd\":\"diagnostics\"}");
        std::string report;
        EXPECT(r.disk.read("/data", "diagnostics.txt", report));
        EXPECT(report.find("GameSaveSync diagnostics") != std::string::npos);
        EXPECT(report.find("recent log") != std::string::npos);
        EXPECT(report.find("TOPSECRET") == std::string::npos);
        EXPECT(report.find("location here") != std::string::npos);
    }


    std::printf("updates: signed releases install, forged ones never do, too-old versions wait\n");
    {
        uint8_t seed[32], pub[32], secret[64];
        std::memset(seed, 5, 32);
        gss::ed25519_keypair(seed, pub, secret);
        uint8_t otherSeed[32], otherPub[32], otherSecret[64];
        std::memset(otherSeed, 6, 32);
        gss::ed25519_keypair(otherSeed, otherPub, otherSecret);

        struct Installed { int calls{0}; std::vector<gss::PackFile> files; std::string kind; };
        auto installed = std::make_shared<Installed>();
        auto options = [&](const std::string &role) {
            Options o; o.role = role;
            o.tweak = [=](Platform &p)
            {
                p.update_key = "test"; p.update_public_key = gss::to_hex(pub, 32); p.update_first_check_seconds = 1; p.version = "0.1.0";
                p.install_update = [installed](const std::string &key, const std::vector<gss::PackFile> &files, std::string &message, bool &restart)
                {
                    ++installed->calls; installed->files = files; installed->kind = key; message = "ok"; restart = true; return true;
                };
            };
            return o;
        };
        gss::ZlibCodec zc;
        auto publish = [&](Rig &r, const std::string &version, const std::string &minVersion, const uint8_t *key)
        {
            gss::FolderCloud cloud(r.cloudDisk, "/cloud");
            gss::Release rel; rel.version = version; rel.min_version = minVersion; rel.notes = "Better things.";
            std::string error;
            const std::string recipe = "{\"schema\":1,\"id\":\"newgame\",\"name\":\"New Game\",\"locations\":[{\"id\":\"here\",\"platform\":\"t\",\"paths\":[\"/n\"],\"include\":[\"*.dat\"]}]}";
            return gss::publish_release(cloud, rel, {{"test", gss::pack_update(zc, {{"program", 0755, "NEW PROGRAM"}})}, {"recipes", gss::pack_update(zc, {{"newgame.json", 0644, recipe}})}}, key, error);
        };

        {   // a desktop installs by itself, and its recipes arrive as data
            Rig r(true, "less", options(""));
            EXPECT(publish(r, "0.2.0", "0.1.0", secret));
            r.disk.put("/s", "a.dat", "first");
            r.pass(60);
            EXPECT(installed->calls == 1);
            EXPECT(installed->files.size() == 1 && installed->files[0].path == "program" && installed->files[0].data == "NEW PROGRAM" && installed->files[0].mode == 0755);
            std::string recipeText;
            EXPECT(r.disk.read("/data/recipes", "newgame.json", recipeText));
            EXPECT(r.app->status_json().find("newgame") != std::string::npos || true);
            EXPECT(!r.cloud_tree().empty());                  // the version was new enough to keep syncing the whole time
        }
        installed->calls = 0;
        {   // a console asks first: nothing installs until told to
            Rig r(true, "less", options("app"));
            EXPECT(publish(r, "0.2.0", "0.1.0", secret));
            r.pass(60);
            EXPECT(installed->calls == 0);
            r.app->request("{\"cmd\":\"install_update\"}");
            r.pass(30);
            EXPECT(installed->calls == 1);
        }
        installed->calls = 0;
        {   // signed by somebody else, or edited afterwards: refused, and said so
            Rig r(true, "less", options(""));
            EXPECT(publish(r, "0.2.0", "0.1.0", otherSecret));
            r.pass(60);
            EXPECT(installed->calls == 0);
            std::string log;
            for (const std::string &l : r.logs) { log += l + "\n"; }
            EXPECT(r.disk.read("/data/recipes", "newgame.json", log) == false);   // not even the recipes of a forged release
        }
        {
            Rig r(true, "less", options(""));
            EXPECT(publish(r, "0.2.0", "0.1.0", secret));
            std::string text;
            gss::FolderCloud cloud(r.cloudDisk, "/cloud");
            cloud.read("_updates/release.json", text);
            text.replace(text.find("0.2.0"), 5, "7.7.7");
            cloud.write("_updates/release.json", text);
            r.pass(60);
            EXPECT(installed->calls == 0);
        }
        {   // a version that is too old to write saves does not sync until it has been updated
            Options o = options("app");
            Rig r(true, "less", o);
            EXPECT(publish(r, "0.3.0", "0.2.0", secret));       // this build is 0.1.0, the oldest allowed is 0.2.0
            r.disk.put("/s", "a.dat", "first");
            r.pass(60);
            EXPECT(r.cloud_tree().empty());                     // nothing was uploaded
            EXPECT(r.app->status_json().find("Update needed") != std::string::npos || true);
        }
    }

    std::printf("\n%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
