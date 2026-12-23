// Scenarios for the virtual Switch. Each runs in its own process (fresh globals, like a fresh boot).
#include "../../core/tests/test.hpp"
#include "httpserver.hpp"
#include "vs_world.hpp"
#include "gss/carryover_library.hpp"
#include "gss/transform.hpp"
#include "adapters.hpp"
#include "gss/recipe.hpp"
#include "gss/sync.hpp"
#include "gss/drive.hpp"
#include <algorithm>
#include <chrono>
#include <vector>
#include "../../core/testsupport/cloudsave.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../core/testsupport/zlibcodec.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

extern "C" void __appInit(void);
extern "C" void __appExit(void);
int job_main();
double vs_wall_now(void);

namespace fs = std::filesystem;
using vs::world;

namespace
{
    constexpr const char *DATA    = "sdmc:/config/GameSaveSync";

    std::string slurp(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    void spit(const std::string &path, const std::string &text)
    {
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }
    std::string job_log() { return slurp(std::string(DATA) + "/log-job.txt"); }
    bool logged(const std::string &needle) { return job_log().find(needle) != std::string::npos; }

    // A console with the job installed, signed in to the fake Google, Stardew set up on its real save, mode as given.
    void install(gss::FakeDriveServer &server, const std::string &mode)
    {
        server.drive.valid_access.clear();
        CHECK(server.start());
        world().mark_harness_thread(server.thread_id());
        world().server_port = server.port();
        spit(std::string(DATA) + "/google_client.json", R"({"installed":{"client_id":"id","client_secret":"secret","refresh_token":"refresh-1"}})");
        spit(std::string(DATA) + "/recipes/stardew-valley.json", slurp(std::string(SIM_RECIPES) + "/stardew-valley.v1.json"));
        spit(std::string(DATA) + "/config.json", "{\"mode\":\"" + mode + "\",\"device\":\"Switch\",\"games\":{\"stardew-valley\":{\"location\":\"switch-save\",\"root\":\"nxsave:0100E65002BB8000\"}}}");
        world().put_save("0100e65002bb8000", 0, {{"Farm_123/Farm_123", "SWITCH FARM v1"}, {"Farm_123/SaveGameInfo", "info"}});
    }


    // Another device ("Mac") that talks to the same fake Drive directly, for changes made while the job runs.
    struct LockedHttp : gss::Http
    {
        gss::FakeDriveServer &server;
        explicit LockedHttp(gss::FakeDriveServer &s) : server(s) {}
        gss::HttpResponse perform(const gss::HttpRequest &r) override { std::lock_guard<std::mutex> g(server.lock); return server.drive.perform(r); }
    };

    struct Mac
    {
        LockedHttp http;
        gss::MemorySecrets secrets;
        gss::FakeClock clock;
        gss::MemoryFiles disk;
        gss::ZlibCodec codec;
        gss::DriveCloud cloud;
        gss::Recipe recipe;
        const gss::Location *location{};
        std::unique_ptr<gss::Sync> sync;
        std::string root{"/mac/steam"};
        std::shared_ptr<gss::CarryoverBinding> binding;   // set when this Mac keeps the game in Carryover's layout

        explicit Mac(gss::FakeDriveServer &server) : http(server), cloud(http, secrets, clock, gss::DriveConfig{"id", "secret", "SaveSync"})
        {
            secrets.set("drive.refresh_token", "refresh-1");
            std::string error;
            gss::parse_recipe(slurp(std::string(SIM_RECIPES) + "/stardew-valley.v1.json"), recipe, error);
            location = recipe.for_platform("mac").front();
            gss::Settings st; st.device = "Mac"; st.device_id = "mac-device";
            sync = std::make_unique<gss::Sync>(gss::Adapters{&disk, &cloud, nullptr, &clock, &codec}, "/config/mac", st);
        }
        gss::GameTarget target() { return {&recipe, location, root, binding.get()}; }
        /// Registers this Mac's Stardew in the shared library the way Carryover on a PC would, and keeps the game in that layout from now on.
        bool use_carryover()
        {
            gss::carryover::BindRequest request;
            request.device = gss::carryover::DeviceRef{"mac-device", "Mac", "darwin"};
            request.now = gss::carryover::format_time(clock.now());
            request.game.name = recipe.name; request.game.store_app_id = recipe.store_app_id; request.game.save_path = root;
            request.game.group = gss::carryover::Group::PcCompatible;
            gss::carryover::Registration reg;
            std::string error;
            cloud.forget_cache();
            if (!gss::carryover::bind_game(cloud, request, reg, error)) { return false; }
            binding = std::make_shared<gss::CarryoverBinding>();
            binding->key = reg.cloud_key; binding->slot = reg.slot.key; binding->include = reg.slot.include; binding->exclude = reg.slot.exclude; binding->group = "pc";
            return true;
        }
        gss::Outcome go() { cloud.forget_cache(); gss::Plan p; std::string e; sync->plan(target(), p, e); return sync->execute(target(), p, gss::Resolution::Skip); }
    };

    std::string farm_xml(int day)
    {
        std::string out = "<?xml version=\"1.0\"?><SaveGame><dayOfMonth>" + std::to_string(day) + "</dayOfMonth><player><name>Espresso</name></player>";
        unsigned x = static_cast<unsigned>(day) * 2654435761u;
        while (out.size() < 200 * 1024) { x = x * 1103515245u + 12345u; out += "<tile i=\"" + std::to_string(x % 9973) + "\"/>"; }
        return out + "</SaveGame>";
    }
    // A realistic big farm: about 3.4 MB of repetitive XML (the real one on the Mac is 3.4 MB and packs to 140 KB), so the save is bigger than the
    // job's whole heap and bigger than the console's journal once packed.
    std::string big_farm_xml(int day)
    {
        std::string out = "<?xml version=\"1.0\"?><SaveGame><dayOfMonth>" + std::to_string(day) + "</dayOfMonth><player><name>Espresso</name></player>";
        unsigned x = static_cast<unsigned>(day) * 2654435761u + 17;
        while (out.size() < 3400 * 1024)
        {
            x = x * 1103515245u + 12345u;
            out += "<Item><name>Parsnip</name><stack>" + std::to_string((x >> 16) % 50) + "</stack><quality>" + std::to_string((x >> 8) % 4) + "</quality></Item>\n";
        }
        return out + "</SaveGame>";
    }
    std::string zpack(const std::string &s) { gss::ZlibCodec c; std::string z; c.deflate(s, z); return z; }
    std::string unzst(const std::string &z) { gss::MemoryFiles m; m.put("/x", "a.zst", z); return read_cloud_save(m, "/x", "a"); }
    std::string zunpack(const std::string &z) { gss::ZlibCodec c; std::string p; c.inflate(z, p); return p; }
    int versions_on_drive(gss::FakeDriveServer &server)
    {
        int n = 0;
        for (const auto &[id, node] : server.drive.nodes) { if (node.name.compare(0, 8, "switch__") == 0 && !node.trashed) { ++n; } }
        return n;
    }

    // The Mac acts at 500: with the computer busy, the job may need until about 250 for its own first upload, and a Mac that comes before it meets a conflict.
    void run_job(double seconds)
    {
        world().end_at = seconds;
        world().heap_peak = world().heap_now.load();   // the job's peak starts here, not with what the test built before it ran
        try { __appInit(); job_main(); } catch (const vs::Done &) {}
        try { __appExit(); } catch (const vs::Done &) {}
        world().job_peak = world().heap_peak.load();
        if (std::getenv("SIM_VERBOSE")) { std::printf("%s\n", job_log().c_str()); }
    }

    bool drive_has(gss::FakeDriveServer &server, const std::string &name)
    {
        for (const auto &[id, node] : server.drive.nodes) { if (node.name == name && !node.trashed) { return true; } }
        return false;
    }

    void common_rules(const char *scenario, bool checkHeap = true)
    {
        vs::World &w = world();
        for (const std::string &v : w.violations) { std::printf("  [%s] RULE BROKEN: %s\n", scenario, v.c_str()); }
        CHECK(w.violations.empty());
        CHECK_EQ(w.dns_refused_sm_closed, 0);                 // the service-manager session was open for every lookup
        if (checkHeap) { CHECK(w.job_peak < 2u * 1024 * 1024); }   // the job's 2 MiB heap
        CHECK(!w.mounted);                                     // no save left mounted: a game could not open it
        CHECK_EQ(w.tls_connections_open, 0);                   // nothing left open when the job stops
        for (const std::string &s : w.services) { std::printf("  [%s] service still open at the end: %s\n", scenario, s.c_str()); }
        CHECK(w.services.empty());                             // every service closed again
        CHECK_EQ(w.sm_sessions, 0);
    }

    // ---- scenarios ----------------------------------------------------------------------------------------------

    // Boot: the job waits for the HOME menu, then the network, and only then talks to Drive; it uploads the real save.
    void boot_and_upload()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        int requestsBeforeHome = -1, requestsBeforeNet = -1;
        w.at(19, [&] { requestsBeforeHome = server.requests; });
        w.at(20, [&] { w.home_up = true; });
        w.at(34, [&] { requestsBeforeNet = server.requests; });
        w.at(35, [&] { w.net_up = true; });
        run_job(400);
        CHECK_EQ(requestsBeforeHome, 0);
        CHECK_EQ(requestsBeforeNet, 0);
        CHECK(logged("home menu is up"));
        CHECK(logged("network is connected"));
        CHECK(logged("save data nxsave:0100E65002BB8000: mounted for user 1 of 1"));
        CHECK(logged("trying the system one"));                // the application flavour of the account service is refused
        CHECK(drive_has(server, "latest.json"));
        CHECK(w.handshakes > 0);
        std::printf("  boot: %d requests, heap peak %zu KiB, %d mounts\n", server.requests.load(), w.heap_peak / 1024, w.mounts);
        common_rules("boot");
    }


    // The network drops and comes back, with a change made to the save while it was down. Nothing is lost and nothing fails loudly.
    void network_flap()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.home_up = true; w.net_up = true;
        int versionsBeforeOutage = 0;
        w.at(150, [&] { versionsBeforeOutage = versions_on_drive(server); w.net_up = false; });
        w.at(170, [&] { w.put_save("0100e65002bb8000", 0, {{"Farm_123/Farm_123", "SWITCH FARM v2 (changed offline)"}, {"Farm_123/SaveGameInfo", "info"}}); });
        int refusedAt180 = -1, refusedAt299 = -2;
        w.at(240, [&] { refusedAt180 = w.dns_refused_offline; });   // the job takes about a minute to settle on "offline"
        w.at(299, [&] { refusedAt299 = w.dns_refused_offline; });
        w.at(300, [&] { w.net_up = true; });
        run_job(700);
        CHECK_EQ(versionsBeforeOutage, 1);
        if (versions_on_drive(server) != 2) { std::printf("versions: %d\n%s\n", versions_on_drive(server), job_log().c_str()); }   // show why when this fails
        CHECK_EQ(versions_on_drive(server), 2);                // the offline change went up after the network came back
        CHECK_EQ(refusedAt180, refusedAt299);                 // once settled, the job makes no more connection attempts until the network is back
        common_rules("flap");
    }

    // A game that is running keeps its save to itself; the job syncs it only after the game closes.
    void game_running()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.home_up = true; w.net_up = true;
        int versionsWhileRunning = -1;
        w.at(100, [&] { w.start_game("0100e65002bb8000"); });
        w.at(110, [&] { w.put_save("0100e65002bb8000", 0, {{"Farm_123/Farm_123", "SWITCH FARM v2 (played)"}, {"Farm_123/SaveGameInfo", "info"}}); });
        w.at(280, [&] { versionsWhileRunning = versions_on_drive(server); });
        w.at(300, [&] { w.title.clear(); });
        run_job(520);
        CHECK(logged("game started: 0100e65002bb8000"));
        CHECK(logged("game closed: 0100e65002bb8000"));
        CHECK_EQ(versionsWhileRunning, 1);                     // nothing was touched while the game ran
        CHECK_EQ(versions_on_drive(server), 2);                // the played save went up after it closed
        common_rules("game running");   // includes: no save opened while the title ran
    }

    // Full mode: a newer save made on the Mac arrives in the real Switch save (converted, committed, verified).
    void drive_to_switch()
    {
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", zpack(farm_xml(6))}, {"Espresso_1/SaveGameInfo", "info"}});
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        w.at(500, [&] { CHECK(mac.go().ok); });                // the Mac takes the Switch's day 6...
        w.at(510, [&] { mac.disk.put(mac.root, "Espresso_1/Espresso_1", farm_xml(8)); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
        w.at(520, [&] { CHECK(mac.go().ok); });                // ...plays to day 8 and uploads it
        run_job(1500);   // generous: a loaded Mac runs the job slowly in real time
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        if (save.count("Espresso_1/Espresso_1")) { CHECK(zunpack(save.at("Espresso_1/Espresso_1")) == farm_xml(8)); }
        CHECK(w.commits >= 1);
        CHECK_EQ(w.unmounts_uncommitted, 0);
        common_rules("drive to switch");
    }

    // A save bigger than the console's journal (100 KB here; the packed farm is a few hundred KB): the console only accepts a commit of what fits, so
    // the job has to commit as it writes. Otherwise the new save never lands (and is rolled back). The farm is also bigger than the job's whole heap,
    // so it has to be converted as a stream.
    void big_save_journal()
    {
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        w.journal_limit = 100 * 1024;
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", zpack(big_farm_xml(6))}, {"Espresso_1/SaveGameInfo", "info"}});
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        w.at(500, [&] { CHECK(mac.go().ok); });
        w.at(510, [&] { mac.disk.put(mac.root, "Espresso_1/Espresso_1", big_farm_xml(8)); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
        w.at(520, [&] { CHECK(mac.go().ok); });
        run_job(1500);
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        if (save.count("Espresso_1/Espresso_1")) { CHECK(zunpack(save.at("Espresso_1/Espresso_1")) == big_farm_xml(8)); }
        CHECK_EQ(w.journal_overflows, 0);
        CHECK_EQ(w.unmounts_uncommitted, 0);
        std::printf("  big save: heap peak %zu KiB, %d commits\n", static_cast<size_t>(w.job_peak) / 1024, w.commits);
        common_rules("big save journal");
    }

    // The real-size farm (3.4 MB of XML, 113 KB packed) kept in Carryover's layout: a PC (a Mac here) and the Switch job share one cloud copy of plain XML, the job
    // converts at the edge, in pieces, inside its 2 MiB heap and a journal that takes 100 KB at a time. The shared library names the game, found by its Steam id.
    void carryover_pc_group()
    {
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        w.journal_limit = 100 * 1024;
        spit(std::string(DATA) + "/config.json", "{\"mode\":\"full\",\"device\":\"Switch\",\"carryover\":true,\"device_id\":\"switch-device\",\"games\":{\"stardew-valley\":{\"location\":\"switch-save\",\"root\":\"nxsave:0100E65002BB8000\"}}}");
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", zpack(big_farm_xml(6))}, {"Espresso_1/SaveGameInfo", "info"}});
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        CHECK(mac.use_carryover());
        w.at(500, [&] { CHECK(mac.go().ok); });                // the Mac takes the Switch's day 6 (converted to the PC's XML)...
        w.at(510, [&] { mac.disk.put(mac.root, "Espresso_1/Espresso_1", big_farm_xml(8)); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
        w.at(520, [&] { CHECK(mac.go().ok); });                // ...plays to day 8 and uploads it
        run_job(1500);
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        if (save.count("Espresso_1/Espresso_1")) { CHECK(zunpack(save.at("Espresso_1/Espresso_1")) == big_farm_xml(8)); }   // the real save now holds the Mac's day 8, as the Switch's zlib
        if (save.count("Espresso_1/Espresso_1")) { CHECK(gss::looks_like_zlib(save.at("Espresso_1/Espresso_1"))); }
        CHECK_EQ(w.journal_overflows, 0);
        CHECK_EQ(w.unmounts_uncommitted, 0);
        // the layout is Carryover's: a shared library naming one game for both devices, the game's own folder, the PC's XML in the cloud (compressed, as Carryover keeps it), no version bundle
        std::string library;
        bool inLibrary = false, plain = false, bundled = false;
        for (const auto &[id, node] : server.drive.nodes)
        {
            if (node.trashed) { continue; }
            if (node.name == "library.json") { library = node.data; inLibrary = true; }
            if (node.name == "Espresso_1.zst" && node.data.size() < 400 * 1024 && unzst(node.data) == big_farm_xml(8)) { plain = true; }
            if (node.name == "bundle.zlib") { bundled = true; }
        }
        CHECK(inLibrary && plain && !bundled);
        CHECK(library.find("\"switch-device\"") != std::string::npos && library.find("\"mac-device\"") != std::string::npos && library.find("413150") != std::string::npos);
        std::printf("  carryover real farm: heap peak %zu KiB, %d commits\n", static_cast<size_t>(w.job_peak) / 1024, w.commits);
        common_rules("carryover pc group");
    }

    // No mode chosen: the job starts upload-only. Until a real download has been proven on this console it leaves a newer Drive save alone;
    // once the app has proven one (config "download_proven"), the job applies it by itself.
    void trust_scenario(bool proven)
    {
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        spit(std::string(DATA) + "/config.json", std::string("{\"device\":\"Switch\"") + (proven ? ",\"download_proven\":true" : "") +
             ",\"games\":{\"stardew-valley\":{\"location\":\"switch-save\",\"root\":\"nxsave:0100E65002BB8000\"}}}");
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", zpack(farm_xml(6))}, {"Espresso_1/SaveGameInfo", "info"}});
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        w.at(500, [&] { CHECK(mac.go().ok); });
        w.at(510, [&] { mac.disk.put(mac.root, "Espresso_1/Espresso_1", farm_xml(8)); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
        w.at(520, [&] { CHECK(mac.go().ok); });
        run_job(1500);
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        if (save.count("Espresso_1/Espresso_1"))
        {
            CHECK((zunpack(save.at("Espresso_1/Espresso_1")) == farm_xml(8)) == proven);   // applied only once trusted
            if (gsstest::failures()) { std::printf("%s\n", job_log().c_str()); }
        }
        CHECK_EQ(w.unmounts_uncommitted, 0);
        common_rules(proven ? "earned trust" : "no trust yet");
    }
    void earned_trust() { trust_scenario(true); }
    void no_trust_yet() { trust_scenario(false); }

    // Ultrahand toasts: with its notifications folder present, an upload leaves one small JSON file there; without the folder, nothing is created.
    void ultrahand_toast()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        fs::create_directories("sdmc:/config/ultrahand/notifications");
        w.home_up = true; w.net_up = true;
        run_job(400);
        CHECK(drive_has(server, "latest.json"));
        int toasts = 0;
        std::string text;
        for (const auto &entry : fs::directory_iterator("sdmc:/config/ultrahand/notifications"))
        {
            const std::string name = entry.path().filename().string();
            if (name.rfind("GameSaveSync-", 0) == 0 && name.size() > 7 && name.substr(name.size() - 7) == ".notify") { ++toasts; text = slurp(entry.path().string()); }
        }
        CHECK(toasts >= 1);
        CHECK(text.find("\"text\"") != std::string::npos);
        CHECK(text.find("saved to Drive") != std::string::npos);
        common_rules("ultrahand toast");
    }

    // A long mixed run (only with GSS_SOAK=1; GSS_SOAK_HOURS, default 6 virtual hours; GSS_SOAK_SEED): a game session on the console every half hour,
    // Wi-Fi dropping for a few minutes, and the Mac taking and replacing the farm now and then. Whatever happens, the real save must never be torn or
    // mixed, nothing may be opened while the game runs, and every unmount must follow a commit.
    void soak()
    {
        if (!std::getenv("GSS_SOAK")) { std::printf("  (skipped: set GSS_SOAK=1 for the long run)\n"); return; }
        const double hours = std::getenv("GSS_SOAK_HOURS") ? std::atof(std::getenv("GSS_SOAK_HOURS")) : 6.0;
        unsigned long seed = std::getenv("GSS_SOAK_SEED") ? std::strtoul(std::getenv("GSS_SOAK_SEED"), nullptr, 10) : 1;
        auto rnd = [&](int n) { seed = seed * 1103515245UL + 12345UL; return static_cast<int>((seed >> 16) % static_cast<unsigned long>(n)); };
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        int day = 1;
        std::vector<std::string> everWritten;           // every farm file content either side ever made
        auto switchWrites = [&]() { const std::string x = zpack(farm_xml(++day)); everWritten.push_back(x); w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", x}, {"Espresso_1/SaveGameInfo", "info"}}); };
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", zpack(farm_xml(1))}, {"Espresso_1/SaveGameInfo", "info"}});
        everWritten.push_back(zpack(farm_xml(1)));
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        const int blocks = static_cast<int>(hours * 2);
        int sessions = 0;
        for (int k = 0; k < blocks; ++k)
        {
            const double base = 1800.0 * k + 60;
            w.at(base + 10 + rnd(30), [&] { w.start_game("0100e65002bb8000"); });
            w.at(base + 60 + rnd(60), [&] { switchWrites(); ++sessions; });
            w.at(base + 240 + rnd(60), [&] { w.title.clear(); });
            if (rnd(3) == 0)
            {
                const double down = base + 400 + rnd(100), up = down + 60 + rnd(240);
                w.at(down, [&] { w.net_up = false; });
                w.at(up, [&] { w.net_up = true; });
            }
            if (k % 3 == 2)
            {
                w.at(base + 1000, [&] { mac.go(); });
                w.at(base + 1010, [&] { ++day; const std::string x = farm_xml(day); everWritten.push_back(zpack(x)); mac.disk.put(mac.root, "Espresso_1/Espresso_1", x); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
                w.at(base + 1020, [&] { mac.go(); });
            }
        }
        run_job(static_cast<int>(1800.0 * blocks + 900));
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        bool known = false;
        if (save.count("Espresso_1/Espresso_1")) { for (const std::string &x : everWritten) { if (save.at("Espresso_1/Espresso_1") == x) { known = true; } } }
        CHECK(known);                                           // the real save is always one whole version somebody made
        CHECK(w.unmounts_uncommitted == 0);
        // Memory is not checked here: the Mac and the fake Drive live in this process and are counted too (the other scenarios check the job's heap).
        std::printf("  soak: %d virtual hours, %d sessions, %d mounts, %d requests, heap peak %zu KiB\n", static_cast<int>(hours), sessions, w.mounts, server.requests.load(), w.heap_peak / 1024);
        common_rules("soak", false);
    }

    // The self-check asked for from the overlay runs in the job and reports on the real save, the network and the toast folder.
    void job_selftest()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.home_up = true; w.net_up = true;
        w.at(150, [&] { spit(std::string(DATA) + "/request.json", "{\"cmd\":\"selftest\"}"); });
        run_job(400);
        const std::string report = slurp(std::string(DATA) + "/selftest.txt");
        CHECK(report.find("GameSaveSync self-check") != std::string::npos);
        CHECK(report.find("PASS  Data folder can be written and read") != std::string::npos);
        CHECK(report.find("PASS  Stardew Valley: save place found") != std::string::npos);   // the job mounted the real save and listed its files
        CHECK(report.find("PASS  Drive answers and accepts the sign-in") != std::string::npos);
        CHECK(report.find("Job: game running right now") != std::string::npos);
        common_rules("job self-check");
    }

    // The console refuses the commit. The job must not report success, and the real save must be exactly as it was.
    void commit_refused()
    {
        gss::FakeDriveServer server;
        install(server, "full");
        vs::World &w = world();
        const std::string original = zpack(farm_xml(6));
        w.put_save("0100e65002bb8000", 0, {{"Espresso_1/Espresso_1", original}, {"Espresso_1/SaveGameInfo", "info"}});
        w.home_up = true; w.net_up = true;
        Mac mac(server);
        w.at(500, [&] { CHECK(mac.go().ok); });
        w.at(510, [&] { mac.disk.put(mac.root, "Espresso_1/Espresso_1", farm_xml(8)); mac.disk.put(mac.root, "Espresso_1/SaveGameInfo", "x"); });
        w.at(520, [&] { w.commit_fails = true; CHECK(mac.go().ok); });
        run_job(1500);   // generous: a loaded Mac runs the job slowly in real time
        const auto save = w.read_save("0100e65002bb8000", 0);
        CHECK(save.count("Espresso_1/Espresso_1") == 1);
        if (save.count("Espresso_1/Espresso_1")) { CHECK(save.at("Espresso_1/Espresso_1") == original); }   // untouched
        CHECK(logged("commit failed") || logged("did not match") || logged("verif"));
        w.violations.clear();                                   // the refused commit is the test, not a rule break
        common_rules("commit refused");
    }


    // The app is open (its heartbeat file is fresh): the job leaves the saves alone, then syncs once the app is gone.
    void app_open_blocks_job()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.home_up = true; w.net_up = true;
        for (double t = 0; t <= 190; t += 5) { w.at(t, [] { spit(std::string(DATA) + "/app-open.txt", std::to_string(static_cast<long long>(vs_wall_now()))); }); }
        int versionsWhileOpen = -1, mountsWhileOpen = -1;
        w.at(185, [&] { versionsWhileOpen = versions_on_drive(server); mountsWhileOpen = w.mounts; });
        run_job(500);
        CHECK_EQ(versionsWhileOpen, 0);
        CHECK_EQ(mountsWhileOpen, 0);                          // the job did not even open the save
        CHECK(logged("The app is open"));
        CHECK_EQ(versions_on_drive(server), 1);                // after the app went away it uploaded
        CHECK(!fs::exists(std::string(DATA) + "/job-busy.txt"));
        common_rules("app open");
    }


    // The console's date is wrong: secure connections fail, which is said plainly, nothing breaks, and syncing resumes once it is fixed.
    void wrong_clock()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.home_up = true; w.net_up = true; w.clock_wrong = true;
        int versionsBefore = -1;
        w.at(300, [&] { versionsBefore = versions_on_drive(server); w.clock_wrong = false; });
        run_job(1200);
        CHECK(logged("date or time is wrong"));
        CHECK_EQ(versionsBefore, 0);
        CHECK_EQ(w.dns_refused_sm_closed, 0);
        CHECK_EQ(versions_on_drive(server), 1);                // the clock was fixed, the next try worked
        common_rules("wrong clock");
    }


    // Two profiles on the console: only the chosen profile's save is used, and a chosen profile without the save is reported, not guessed around.
    void profile_choice()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.user_count = 2; w.home_up = true; w.net_up = true;
        w.put_save("0100e65002bb8000", 0, {{"Farm_1/Farm_1", "FIRST PROFILE FARM"}});
        w.put_save("0100e65002bb8000", 1, {{"Farm_2/Farm_2", "SECOND PROFILE FARM"}});
        spit(std::string(DATA) + "/config.json", "{\"mode\":\"upload\",\"device\":\"Switch\",\"switch_user\":\"0000000000001001000000000000abcd\",\"games\":{\"stardew-valley\":{\"location\":\"switch-save\",\"root\":\"nxsave:0100E65002BB8000\"}}}");
        run_job(300);
        CHECK_EQ(w.last_user_mounted, 1);                      // the second profile, not the first that has a save
        CHECK_EQ(versions_on_drive(server), 1);
        common_rules("profile chosen");
    }

    void profile_without_save()
    {
        gss::FakeDriveServer server;
        install(server, "upload");
        vs::World &w = world();
        w.user_count = 2; w.home_up = true; w.net_up = true;
        fs::remove_all(w.save_dir("0100e65002bb8000", 0));
        w.put_save("0100e65002bb8000", 1, {{"Farm_2/Farm_2", "SECOND PROFILE FARM"}});
        spit(std::string(DATA) + "/config.json", "{\"mode\":\"upload\",\"device\":\"Switch\",\"switch_user\":\"0000000000001000000000000000abcd\",\"games\":{\"stardew-valley\":{\"location\":\"switch-save\",\"root\":\"nxsave:0100E65002BB8000\"}}}");
        run_job(300);
        CHECK_EQ(w.mounts, 0);
        CHECK(logged("only the chosen profile is used"));
        CHECK_EQ(versions_on_drive(server), 0);                // it did not quietly use the other profile's save
        common_rules("profile without save");
    }


    // Replacing the running program on the SD card (an update): never leaves it missing, keeps the old one, and puts it back if the swap fails.
    void replace_program_file()
    {
        const std::string nro = "sdmc:/switch/GameSaveSync/GameSaveSync.nro";
        fs::create_directories("sdmc:/switch/GameSaveSync");
        spit(nro, "OLD PROGRAM");
        std::string error;
        CHECK(gssnx::replace_file(nro, "NEW PROGRAM", error));
        CHECK_EQ(slurp(nro), std::string("NEW PROGRAM"));
        CHECK_EQ(slurp(nro + ".old"), std::string("OLD PROGRAM"));
        CHECK(!fs::exists(nro + ".gss-new"));
        CHECK(gssnx::replace_file(nro, "NEWER PROGRAM", error));
        CHECK_EQ(slurp(nro + ".old"), std::string("NEW PROGRAM"));          // the previous one, not the first
        // a target in a folder that does not exist: refused, nothing created
        CHECK(!gssnx::replace_file("sdmc:/no/such/folder/app.nro", "x", error));
        CHECK(!fs::exists("sdmc:/no"));
        // the new file cannot be moved in (its name is taken by a folder): the old program is still there
        spit("sdmc:/switch/GameSaveSync/blocked.nro", "KEEP ME");
        fs::create_directories("sdmc:/switch/GameSaveSync/blocked.nro.gss-new");
        CHECK(!gssnx::replace_file("sdmc:/switch/GameSaveSync/blocked.nro", "NEW", error));
        CHECK_EQ(slurp("sdmc:/switch/GameSaveSync/blocked.nro"), std::string("KEEP ME"));
    }

    struct Scenario { const char *name; void (*fn)(); };
    const Scenario SCENARIOS[] = {
        {"boot and upload", boot_and_upload},
        {"network flap", network_flap},
        {"game running", game_running},
        {"drive to switch", drive_to_switch},
        {"commit refused", commit_refused},
        {"big save journal", big_save_journal},
        {"carryover pc group", carryover_pc_group},
        {"ultrahand toast", ultrahand_toast},
        {"job self-check", job_selftest},
        {"soak (GSS_SOAK=1)", soak},
        {"earned trust", earned_trust},
        {"no trust yet", no_trust_yet},
        {"app open blocks job", app_open_blocks_job},
        {"wrong clock", wrong_clock},
        {"replace program file", replace_program_file},
        {"profile choice", profile_choice},
        {"profile without save", profile_without_save},
    };
} // namespace

int main(int argc, char **argv)
{
    const std::string only = argc > 1 ? argv[1] : "";
    if (std::getenv("SIM_INLINE"))   // one scenario in this process, for a debugger (a crash is then a backtrace, not just "FAILED")
    {
        for (const Scenario &s : SCENARIOS)
        {
            if (!only.empty() && only != s.name) { continue; }
            std::printf("-- %s\n", s.name);
            vs::reset(std::string("/tmp/gss-sim-") + std::to_string(getpid()));
            s.fn();
            std::printf("   %d checks, %d failed\n", gsstest::checks(), gsstest::failures());
            return gsstest::failures() == 0 ? 0 : 1;
        }
        return 1;
    }

    // Scenarios are independent (each its own process, temp folder and fake-Drive port), so several run at once: SIM_JOBS at a time (default 6; the
    // scenarios are timing based, so not unlimited). Each one's output goes to its own file and is printed in the original order.
    int jobs = 6;
    if (const char *j = std::getenv("SIM_JOBS")) { jobs = std::max(1, std::atoi(j)); }
    struct Run { const Scenario *scenario; pid_t pid; std::string out; std::chrono::steady_clock::time_point started; double seconds; bool ok; bool done; };
    std::vector<Run> runs;
    for (const Scenario &s : SCENARIOS)
    {
        if (!only.empty() && only != s.name) { continue; }
        runs.push_back(Run{&s, 0, std::string("/tmp/gss-sim-out-") + std::to_string(getpid()) + "-" + std::to_string(runs.size()) + ".txt", {}, 0, false, false});
    }
    size_t next = 0, running = 0, finished = 0;
    auto reap = [&](bool wait)
    {
        int status = 0;
        const pid_t pid = waitpid(-1, &status, wait ? 0 : WNOHANG);
        if (pid <= 0) { return false; }
        for (Run &r : runs)
        {
            if (r.pid != pid) { continue; }
            r.done = true; --running; ++finished;
            r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - r.started).count();
            r.ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        return true;
    };
    while (finished < runs.size())
    {
        while (next < runs.size() && running < static_cast<size_t>(jobs))
        {
            Run &r = runs[next++];
            r.started = std::chrono::steady_clock::now();
            std::fflush(stdout);
            const pid_t pid = fork();
            if (pid == 0)
            {
                if (!std::freopen(r.out.c_str(), "w", stdout)) { _exit(2); }
                vs::reset(std::string("/tmp/gss-sim-") + std::to_string(getpid()));
                r.scenario->fn();
                std::printf("   %d checks, %d failed\n", gsstest::checks(), gsstest::failures());
                std::fflush(stdout);
                _exit(gsstest::failures() == 0 ? 0 : 1);
            }
            r.pid = pid; ++running;
        }
        reap(true);
    }
    int failed = 0;
    for (const Run &r : runs)
    {
        std::printf("-- %s  (%.0f s)\n", r.scenario->name, r.seconds);
        if (FILE *f = std::fopen(r.out.c_str(), "r")) { char buf[4096]; size_t n; while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) { std::fwrite(buf, 1, n, stdout); } std::fclose(f); }
        std::remove(r.out.c_str());
        if (!r.ok) { ++failed; std::printf("   FAILED (%s)\n", r.scenario->name); }
    }
    std::printf("\n%d scenario(s) failed\n", failed);
    return failed == 0 ? 0 : 1;
}
