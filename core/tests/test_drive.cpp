#include "gss/carryover.hpp"
#include "gss/drive.hpp"
#include "gss/recipe.hpp"
#include "gss/transform.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/fakedrive.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <memory>

using namespace gss;

namespace
{
    // A clock that records how long it was asked to sleep, so back-off can be checked without waiting.
    struct SleepyClock : FakeClock
    {
        double slept{0};
        int sleeps{0};
        void sleep(double seconds) override { slept += seconds; ++sleeps; }
    };

    struct Rig
    {
        FakeDrive server;
        MemorySecrets secrets;
        SleepyClock clock;
        DriveConfig config{"client-id", "client-secret", "SaveSync"};
        std::unique_ptr<DriveCloud> drive;

        Rig() { server.valid_access.clear(); drive = std::make_unique<DriveCloud>(server, secrets, clock, config); }
        void fresh() { drive = std::make_unique<DriveCloud>(server, secrets, clock, config); }   // a new run, empty caches
        void sign_in()
        {
            DeviceCode code; std::string error;
            drive->begin_sign_in(code, error);
            while (drive->poll_sign_in(code, error) != SignInStatus::Done) {}
        }
    };
}

void test_drive_sign_in()
{
    Rig rig;
    CHECK(!rig.drive->signed_in());
    DeviceCode code;
    std::string error;
    CHECK(rig.drive->begin_sign_in(code, error));
    CHECK_EQ(code.user_code, std::string("ABC-DEF"));
    CHECK_EQ(code.url, std::string("https://www.google.com/device"));

    rig.server.pending_polls = 2;
    CHECK(rig.drive->poll_sign_in(code, error) == SignInStatus::Waiting);
    CHECK(rig.drive->poll_sign_in(code, error) == SignInStatus::Waiting);
    CHECK(rig.drive->poll_sign_in(code, error) == SignInStatus::Done);
    CHECK(rig.drive->signed_in());
    CHECK_EQ(rig.secrets.values["drive.refresh_token"], std::string("refresh-1"));

    rig.drive->sign_out();
    CHECK(!rig.drive->signed_in());
    std::string data;
    CHECK(rig.drive->read("a/b.txt", data) == Result::Error);        // not signed in: an error, not a crash
    CHECK(rig.drive->needs_sign_in());
}

void test_drive_files()
{
    Rig rig;
    rig.sign_in();
    Cloud &cloud = *rig.drive;

    std::string data;
    CHECK(cloud.read("game/latest.json", data) == Result::NotFound);
    std::vector<CloudEntry> entries;
    CHECK(cloud.list("game", entries) == Result::NotFound);

    CHECK(cloud.write("game/latest.json", "one"));
    CHECK(cloud.write("game/versions/mac__1/user1.dat", "bytes with \r\n--boundary and \xff binary"));
    CHECK(cloud.write("game/latest.json", "two"));                      // replace, not duplicate
    CHECK(cloud.read("game/latest.json", data) == Result::Ok);
    CHECK_EQ(data, std::string("two"));
    CHECK(cloud.read("game/versions/mac__1/user1.dat", data) == Result::Ok);
    CHECK_EQ(data, std::string("bytes with \r\n--boundary and \xff binary"));

    CHECK(cloud.list("game", entries) == Result::Ok);
    CHECK_EQ(entries.size(), size_t(2));
    int files = 0, dirs = 0;
    for (const CloudEntry &e : entries) { e.is_dir ? ++dirs : ++files; }
    CHECK(files == 1 && dirs == 1);

    // A fresh run (empty caches) sees the same tree: nothing was only in memory.
    rig.fresh();
    CHECK(rig.drive->read("game/latest.json", data) == Result::Ok);
    CHECK_EQ(data, std::string("two"));

    // remove goes to the trash, not a permanent delete: the folder still exists on the server, flagged as trashed.
    CHECK(rig.drive->remove("game/versions/mac__1"));
    CHECK(rig.drive->read("game/versions/mac__1/user1.dat", data) == Result::NotFound);
    bool trashedExists = false;
    for (const auto &[id, node] : rig.server.nodes) { if (node.name == "mac__1" && node.trashed) { trashedExists = true; } }
    CHECK(trashedExists);
    CHECK(rig.drive->remove("game/versions/never-existed"));             // already gone counts as success
}

void test_drive_auth_and_retries()
{
    Rig rig;
    rig.sign_in();
    CHECK(rig.drive->write("g/a.txt", "x"));
    const int tokenCallsBefore = rig.server.token_calls;

    // The access token goes stale: one silent refresh, then it carries on.
    rig.server.expire_access();
    std::string data;
    CHECK(rig.drive->read("g/a.txt", data) == Result::Ok);
    CHECK_EQ(rig.server.token_calls, tokenCallsBefore + 1);

    // Rate limiting: back off and succeed.
    rig.server.fail_status = 429;
    rig.server.fail_count  = 2;
    CHECK(rig.drive->write("g/b.txt", "y"));
    CHECK(rig.clock.sleeps >= 2);
    CHECK(rig.clock.slept >= 3);                                          // 1s then 2s
    CHECK_EQ(rig.server.live_children(rig.server.find_id(rig.server.find_id("root", "SaveSync"), "g")), 2);

    // Server errors that never clear end in a clear failure, not a hang.
    rig.server.fail_status = 503;
    rig.server.fail_count  = 100;
    CHECK(!rig.drive->write("g/c.txt", "z"));
    CHECK(!rig.drive->last_error().empty());
    rig.server.fail_count = 0;

    // A revoked sign-in is reported as "sign in again", not as a generic failure.
    rig.server.expire_access();
    rig.server.refresh_revoked = true;
    rig.fresh();
    rig.secrets.values["drive.refresh_token"] = "refresh-1";
    CHECK(rig.drive->read("g/a.txt", data) == Result::Error);
    CHECK(rig.drive->needs_sign_in());
    CHECK(rig.drive->last_error().find("Sign in again") != std::string::npos);
}

void test_drive_paging_and_duplicates()
{
    Rig rig;
    rig.sign_in();
    rig.server.page_size = 2;
    for (int i = 0; i < 5; ++i) { CHECK(rig.drive->write("g/f" + std::to_string(i) + ".txt", "d")); }
    rig.fresh();
    std::vector<CloudEntry> entries;
    CHECK(rig.drive->list("g", entries) == Result::Ok);
    CHECK_EQ(entries.size(), size_t(5));                                  // every page was read

    // Duplicate folders (as we saw on the real Drive): the oldest wins, so every device agrees.
    Rig dup;
    const std::string first  = dup.server.add_folder("root", "SaveSync");
    const std::string second = dup.server.add_folder("root", "SaveSync");
    dup.server.nodes[second].data = "second";
    const std::string game = dup.server.add_folder(first, "g");
    dup.server.nodes[dup.server.find_id(game, "x")].name.clear();
    dup.sign_in();
    CHECK(dup.drive->write("g/file.txt", "in-the-oldest-folder"));
    CHECK(!dup.server.find_id(first, "g").empty());
    CHECK_EQ(dup.server.live_children(second), 0);
}

void test_sync_over_drive()
{
    FakeDrive server;
    SleepyClock macClock, swClock;
    MemoryFiles macDisk, swDisk;
    MemorySecrets macSecrets, swSecrets;
    DriveConfig config{"client-id", "client-secret", "SaveSync"};

    Recipe recipe;
    std::string error;
    parse_recipe(R"({"id":"insaniquarium","name":"Insaniquarium","locations":[{"id":"here","platform":"test","paths":["/saves"],"include":["*.dat"]}]})", recipe, error);
    GameTarget target{&recipe, recipe.find_location("here"), "/saves"};

    // Each call builds a fresh DriveCloud and Sync, like a real run of the app.
    auto run = [&](MemoryFiles &disk, MemorySecrets &secrets, SleepyClock &clock, const std::string &device, Resolution resolution) {
        DriveCloud drive(server, secrets, clock, config);
        if (!drive.signed_in())
        {
            DeviceCode code; std::string e;
            drive.begin_sign_in(code, e);
            while (drive.poll_sign_in(code, e) != SignInStatus::Done) {}
        }
        Settings settings;
        settings.device = device;
        settings.keep   = 2;
        Sync sync(Adapters{&disk, &drive, nullptr, &clock}, "/config", settings);
        Plan plan; std::string e;
        sync.plan(target, plan, e);
        Outcome out = sync.execute(target, plan, resolution);
        if (!out.ok) { std::printf("    sync error: %s\n", out.message.c_str()); }
        return std::make_pair(out, plan.action);
    };
    auto read = [](MemoryFiles &disk, const std::string &f) { std::string d; disk.read("/saves", f, d); return d; };

    macDisk.put("/saves", "user1.dat", "mac-progress");
    macDisk.put("/saves", "users.dat", "Crab");
    auto result = run(macDisk, macSecrets, macClock, "Macbook", Resolution::Skip);
    CHECK(result.first.ok && result.second == Action::Upload);

    result = run(swDisk, swSecrets, swClock, "Switch", Resolution::Skip);
    CHECK(result.first.ok && result.second == Action::Download);
    CHECK_EQ(read(swDisk, "user1.dat"), std::string("mac-progress"));

    // Both change: conflict, the Switch picks the Mac's and its own save is kept on Drive.
    macDisk.put("/saves", "user1.dat", "mac-2");
    swDisk.put("/saves", "user1.dat", "switch-2");
    CHECK(run(macDisk, macSecrets, macClock, "Macbook", Resolution::Skip).first.ok);
    result = run(swDisk, swSecrets, swClock, "Switch", Resolution::CloudActive);
    CHECK(result.second == Action::Conflict && result.first.ok);
    CHECK_EQ(read(swDisk, "user1.dat"), std::string("mac-2"));

    bool switchSaveKept = false;
    for (const auto &[id, node] : server.nodes)
    {
        if (node.data == "switch-2" && !node.trashed) { switchSaveKept = true; }
    }
    CHECK(switchSaveKept);

    // Another round of churn on one device: pruning trashes old versions, never the kept one or the active one.
    for (int i = 0; i < 4; ++i)
    {
        macDisk.put("/saves", "user1.dat", "churn-" + std::to_string(i));
        CHECK(run(macDisk, macSecrets, macClock, "Macbook", Resolution::Skip).first.ok);
    }
    bool stillThere = false;
    for (const auto &[id, node] : server.nodes) { if (node.data == "switch-2" && !node.trashed) { stillThere = true; } }
    CHECK(stillThere);
    CHECK(run(swDisk, swSecrets, swClock, "Switch", Resolution::Skip).first.ok);
    CHECK_EQ(read(swDisk, "user1.dat"), std::string("churn-3"));
}


namespace
{
    std::string blob(size_t size, unsigned seed = 1)
    {
        std::string out;
        out.reserve(size);
        unsigned x = seed * 2654435761u + 17;
        while (out.size() < size) { x = x * 1103515245u + 12345u; out.push_back(static_cast<char>('a' + (x >> 16) % 26)); }
        return out;
    }

    // Writes `data` through begin_write in pieces of an awkward size.
    bool put_streamed(Cloud &cloud, const std::string &path, const std::string &data)
    {
        std::unique_ptr<FileWriter> writer = cloud.begin_write(path);
        if (!writer) { return false; }
        for (size_t at = 0; at < data.size(); at += 10007) { if (!writer->write(data.data() + at, std::min<size_t>(10007, data.size() - at))) { writer->abort(); return false; } }
        return writer->commit();
    }

    // Reads it all back through open_read in pieces of another awkward size.
    bool get_streamed(Cloud &cloud, const std::string &path, std::string &out, uint64_t *size = nullptr)
    {
        std::unique_ptr<FileReader> reader;
        if (cloud.open_read(path, reader) != Result::Ok || !reader) { return false; }
        if (size) { *size = reader->size(); }
        out.clear();
        char piece[7919];
        for (;;) { const size_t got = reader->read(piece, sizeof(piece)); if (got == 0) { break; } out.append(piece, got); }
        return out.size() == reader->size();
    }
} // namespace

void test_drive_streaming()
{
    const size_t CHUNK = 256 * 1024;
    // ---- files of every awkward size round-trip, in ranges and chunks no bigger than 256 KiB ---------------------------------------------------
    {
        Rig rig;
        rig.sign_in();
        for (size_t size : {size_t(0), size_t(1), CHUNK - 1, CHUNK, CHUNK + 1, 2 * CHUNK, 2 * CHUNK + 1, 5 * CHUNK + 123})
        {
            const std::string data = blob(size, static_cast<unsigned>(size % 97 + 1));
            const std::string path = "games/g/current/saves/f" + std::to_string(size);
            CHECK(put_streamed(*rig.drive, path, data));
            std::string back;
            uint64_t reported = 0;
            CHECK(get_streamed(*rig.drive, path, back, &reported));
            CHECK(back == data && reported == size);
        }
        CHECK(rig.server.largest_request_body <= CHUNK + 1024);                      // never more than a chunk (a single small request adds its envelope)
        CHECK(rig.server.largest_response_body <= CHUNK / 2);                        // and never more than a range (128 KiB) in one answer
        CHECK_EQ(rig.server.resumable_sessions, 4);                                  // the sizes above one chunk; the others went in a single request
        CHECK(rig.server.range_reads >= 24);
        for (size_t size : {size_t(0), size_t(1), 5 * CHUNK + 123})                  // the ordinary whole-file read sees the same files
        {
            std::string whole;
            CHECK(rig.drive->read("games/g/current/saves/f" + std::to_string(size), whole) == Result::Ok && whole.size() == size);
        }
        std::unique_ptr<FileReader> reader;
        CHECK(rig.drive->open_read("games/g/current/saves/missing", reader) == Result::NotFound);
        CHECK(rig.drive->open_read("nowhere/at/all", reader) == Result::NotFound);
    }

    // ---- the change feed names Carryover's game folders too (games/<key>/manifest.json), as well as our own latest.json ------------------------------------
    {
        Rig rig;
        rig.sign_in();
        CHECK(rig.drive->write("ours/latest.json", "1"));
        CHECK(rig.drive->write("games/key-1/manifest.json", "1"));
        CHECK(rig.drive->write("games/key-2/manifest.json", "1"));
        std::string token;
        std::vector<std::string> games;
        CHECK(rig.drive->changes_since(token, games) && !token.empty());           // the starting point
        CHECK(rig.drive->write("games/key-2/manifest.json", "2"));                  // Carryover's pointer changed
        CHECK(rig.drive->write("games/key-2/current/saves/a", "x"));                // a save file alone says nothing
        CHECK(rig.drive->write("games/key-1/lock.json", "x"));                      // neither does a lock
        CHECK(rig.drive->changes_since(token, games));
        CHECK(games == std::vector<std::string>{"key-2"});
        CHECK(rig.drive->write("ours/latest.json", "2"));
        CHECK(rig.drive->changes_since(token, games) && games == std::vector<std::string>{"ours"});
    }

    // ---- the folder may be a path of several folders, and may start somewhere other than the top of My Drive (Carryover's remoteRoot, rclone's root_folder_id) ------
    {
        Rig rig;
        rig.config.root_name = "Games/Carryover";
        rig.fresh();
        rig.sign_in();
        CHECK(rig.drive->write("library.json", "{}"));
        CHECK(rig.drive->write("games/key-1/manifest.json", "1"));
        const std::string games = rig.server.find_id(rig.server.find_id("root", "Games"), "Carryover");
        CHECK(!games.empty() && !rig.server.find_id(games, "library.json").empty());   // one folder inside the other, nothing at the top but "Games"
        CHECK(rig.server.find_id("root", "library.json").empty() && rig.server.find_id("root", "Carryover").empty());
        std::string token;
        std::vector<std::string> changed;
        CHECK(rig.drive->changes_since(token, changed));
        CHECK(rig.drive->write("games/key-1/manifest.json", "2"));
        CHECK(rig.drive->changes_since(token, changed) && changed == std::vector<std::string>{"key-1"});   // the feed finds game folders below a nested root too

        Rig under;
        const std::string start = under.server.add_folder("root", "Elsewhere");
        under.config.root_folder_id = start;
        under.config.root_name      = "Carryover";
        under.fresh();
        under.sign_in();
        CHECK(under.drive->write("library.json", "{}"));
        CHECK(!under.server.find_id(under.server.find_id(start, "Carryover"), "library.json").empty());   // inside the folder it was told to start from
        CHECK(under.server.find_id("root", "Carryover").empty());
        std::string back;
        under.fresh();
        CHECK(under.drive->read("library.json", back) == Result::Ok && back == "{}");
    }

    // ---- a file appears only when all of it is in; an abort leaves the old one ---------------------------------------------------------------
    {
        Rig rig;
        rig.sign_in();
        CHECK(put_streamed(*rig.drive, "g/save", "OLD CONTENT"));
        const std::string old = "OLD CONTENT";
        const std::string fresh = blob(3 * CHUNK + 5, 9);
        std::unique_ptr<FileWriter> writer = rig.drive->begin_write("g/save");
        CHECK(writer != nullptr);
        for (size_t at = 0; at < 2 * CHUNK + 100; at += 10000) { CHECK(writer->write(fresh.data() + at, std::min<size_t>(10000, fresh.size() - at))); }
        std::string seen;
        CHECK(rig.drive->read("g/save", seen) == Result::Ok && seen == old);        // chunks have been sent, the file is still the old one
        writer->abort();
        CHECK(rig.drive->read("g/save", seen) == Result::Ok && seen == old);
        CHECK(rig.server.sessions.empty());                                         // the session was cancelled
        // a new file that is aborted never exists
        std::unique_ptr<FileWriter> second = rig.drive->begin_write("g/never");
        const std::string big = blob(2 * CHUNK, 3);
        CHECK(second->write(big.data(), big.size()));
        second->abort();
        std::string none;
        CHECK(rig.drive->read("g/never", none) == Result::NotFound);
        // a completed big update replaces it
        CHECK(put_streamed(*rig.drive, "g/save", fresh));
        CHECK(rig.drive->read("g/save", seen) == Result::Ok && seen == fresh);
        // writing after commit or abort is refused
        std::unique_ptr<FileWriter> done = rig.drive->begin_write("g/x");
        CHECK(done->write("a", 1) && done->commit() && !done->write("b", 1) && !done->commit());
    }

    // ---- trouble in the middle: refused answers, and an answer lost after Drive took the chunk -------------------------------------------------
    {
        Rig rig;
        rig.sign_in();
        const std::string data = blob(4 * CHUNK + 777, 5);
        rig.server.fail_status = 503; rig.server.fail_count = 3;                    // the first calls are turned away; the client waits and tries again
        CHECK(put_streamed(*rig.drive, "g/a", data));
        std::string back;
        CHECK(rig.drive->read("g/a", back) == Result::Ok && back == data);
        rig.server.lose_answers = 2;                                                // two chunks arrive but their answers do not: sent again, not doubled
        CHECK(put_streamed(*rig.drive, "g/b", data));
        CHECK(rig.drive->read("g/b", back) == Result::Ok && back == data);
        CHECK_EQ(rig.server.lose_answers, 0);
        rig.server.expire_access();                                                 // the token expires mid-way: refreshed, carried on
        CHECK(put_streamed(*rig.drive, "g/c", data));
        CHECK(rig.drive->read("g/c", back) == Result::Ok && back == data);
        // a hard refusal fails the writer cleanly
        rig.server.fail_status = 400; rig.server.fail_count = 1000;
        std::unique_ptr<FileWriter> refused = rig.drive->begin_write("g/d");
        bool failed = false;
        for (int i = 0; i < 100 && !failed; ++i) { failed = !refused->write(data.data(), 20000); }
        CHECK(failed && !refused->commit());
        rig.server.fail_count = 0;
        CHECK(rig.drive->read("g/d", back) == Result::NotFound);
    }

    // ---- the whole path: a Switch-format device and a PC through Drive with a real-size farm -------------------------------------------------------
    {
        const char *RECIPE = R"({"schema":1,"id":"stardew","name":"Stardew Valley","locations":[
            {"id":"switch-save","group":"pc","platform":"switch","paths":["/save"],"include":["*/*"],"exclude":["*_old"]},
            {"id":"pc","platform":"mac","paths":["/pc"],"include":["*/*"],"exclude":["*_old"]}],
          "transforms":[
            {"from":"switch-save","to":"pc","steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
            {"from":"pc","to":"switch-save","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}]})";
        Recipe recipe; std::string error;
        CHECK(parse_recipe(RECIPE, recipe, error));
        auto farm = [](int day)
        {
            std::string out = "<SaveGame><dayOfMonth>" + std::to_string(day) + "</dayOfMonth>";
            unsigned x = static_cast<unsigned>(day) * 2654435761u + 17;
            while (out.size() < 3400 * 1024) { x = x * 1103515245u + 12345u; out += "<Item><name>Parsnip</name><stack>" + std::to_string((x >> 16) % 50) + "</stack><id>"; for (int i = 0; i < 60; ++i) { x = x * 1103515245u + 12345u; out += static_cast<char>('0' + (x >> 16) % 64); } out += "</id></Item>\n"; }   // hard to compress, so what goes up is big too
            return out + "</SaveGame>";
        };
        ZlibCodec codec;
        Rig rig;
        rig.sign_in();
        MemoryFiles pcDisk, swDisk;
        FakeClock pcClock, swClock;
        carryover::Syncer pc(*rig.drive, pcDisk, pcClock, carryover::Device{"pc-1", "Desktop"}, "/state", 3);
        carryover::Syncer sw(*rig.drive, swDisk, swClock, carryover::Device{"sw-1", "Switch"}, "/state", 3, &codec);
        carryover::Slot pcSlot{"saves", "/pc", {}, {"*_old"}};
        carryover::Slot swSlot{"saves", "/save", {}, {"*_old"}};
        swSlot.to_cloud = recipe.find_transform("switch-save", "pc");
        swSlot.from_cloud = recipe.find_transform("pc", "switch-save");
        auto sync = [&](carryover::Syncer &who, const carryover::Slot &slot, carryover::Action expect)
        {
            carryover::Plan plan; std::string e;
            if (!who.plan("g1", {slot}, plan, e)) { std::printf("    plan failed: %s\n", e.c_str()); return false; }
            if (plan.action != expect) { std::printf("    planned %d, expected %d\n", static_cast<int>(plan.action), static_cast<int>(expect)); return false; }
            const carryover::Outcome out = who.apply("g1", {slot}, plan);
            if (!out.ok) { std::printf("    apply failed: %s\n", out.message.c_str()); }
            return out.ok;
        };
        const std::string day6 = farm(6), day8 = farm(8);
        pcDisk.put("/pc", "Farm_1/Farm_1", day6);
        pcDisk.put("/pc", "Farm_1/SaveGameInfo", "<Farmer>6</Farmer>");
        CHECK(sync(pc, pcSlot, carryover::Action::Push));
        CHECK(sync(sw, swSlot, carryover::Action::Pull));
        std::string packed, plain;
        CHECK(swDisk.read("/save", "Farm_1/Farm_1", packed) && looks_like_zlib(packed) && codec.inflate(packed, plain) && plain == day6);
        CHECK(sync(sw, swSlot, carryover::Action::None));
        std::string z; codec.deflate(day8, z);
        swDisk.put("/save", "Farm_1/Farm_1", z);
        CHECK(sync(sw, swSlot, carryover::Action::Push));                           // also writes the backup of day 6 as a zip, streamed
        CHECK(sync(pc, pcSlot, carryover::Action::Pull));
        std::string pcBack;
        CHECK(pcDisk.read("/pc", "Farm_1/Farm_1", pcBack) && pcBack == day8);
        size_t cloudBackups = 0, localBackups = 0;   // one of the cloud's day 6 (before the Switch's upload); the PC's download had nothing to back up
        for (const std::string &name : sw.backups("g1")) { (name.find("_local") == std::string::npos ? cloudBackups : localBackups) += 1; }
        CHECK_EQ(cloudBackups, size_t(1));
        // a 3.4 MB file moved in both directions, and nothing bigger than a chunk was ever in one request or one answer
        CHECK(rig.server.largest_request_body <= CHUNK + 1024);
        CHECK(rig.server.largest_response_body <= CHUNK);
        CHECK(rig.server.resumable_sessions >= 3);
    }
}
