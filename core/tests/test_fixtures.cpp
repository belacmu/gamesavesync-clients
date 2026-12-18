// The shared fixture cases (fixtures/cases/): cloud folders written by Carryover's own engine and library store, with what a reader must find in each one
// (expect.json, read back by Carryover, never by us). This reads every case the way a device would, and checks that we report the same: the current save
// (files, sizes, hashes, stored sizes, the plain content after a pull), every backup (name, kind, device, pinned, what its zip holds), the lock and when it
// stops counting, what happens on a first sync with different things on the device, and the library (games, slots, paths, launch settings, read-only).
// See fixtures/README.md.
#include "gss/carryover.hpp"
#include "gss/carryover_library.hpp"
#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/zipread.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace gss;
using namespace gss::carryover;
namespace fs = std::filesystem;

namespace
{
    // GSS_FIXTURE_DIR points at freshly generated cases (tools/upstream-check.sh does that against a newer Carryover).
    std::string cases_dir() { const char *dir = std::getenv("GSS_FIXTURE_DIR"); return dir && *dir ? dir : "../fixtures/cases"; }

    std::string slurp(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    }

    // The case's cloud/ folder, as a fake disk with the cloud at /cloud.
    void load_cloud(const fs::path &caseDir, MemoryFiles &disk)
    {
        disk.roots.insert("/cloud");
        const fs::path root = caseDir / "cloud";
        for (const auto &entry : fs::recursive_directory_iterator(root))
        {
            if (!entry.is_regular_file()) { continue; }
            disk.put("/cloud", fs::relative(entry.path(), root).generic_string(), slurp(entry.path()));
        }
    }

    bool read_json(const fs::path &path, Json &out) { return Json::parse(slurp(path), out); }

    const char *action_name(Action action)
    {
        switch (action) { case Action::Push: return "push"; case Action::Pull: return "pull"; case Action::Conflict: return "conflict"; default: return "none"; }
    }

    struct Reader
    {
        MemoryFiles cloudDisk, local, state;
        FakeClock clock;
        ZlibCodec codec;
        FolderCloud cloud{cloudDisk, "/cloud"};
        Syncer syncer;
        std::vector<Slot> slots;
        Reader(const fs::path &caseDir, const std::string &deviceId, const std::string &deviceName)
            : syncer(cloud, local, clock, Device{deviceId, deviceName}, "/state", 5, &codec)
        {
            load_cloud(caseDir, cloudDisk);
            state.roots.insert("/state");
            local.roots.insert("/saves");
            slots.push_back(Slot{"saves", "/saves", {}, {}, {}, {}, nullptr, nullptr});
        }
    };

    // What the cloud's current save must be: the manifest as read, and (after a pull to an empty device) every file's size and hash.
    void check_current(const std::string &name, const fs::path &dir, const Json &expect)
    {
        const Json &current = expect.get("current");
        if (!current.is_object()) { return; }
        Reader reader(dir, "reader-1", "Reader");
        Plan plan;
        std::string error;
        CHECK(reader.syncer.plan(expect.get("game").str(), reader.slots, plan, error));
        if (!error.empty()) { std::printf("  %s: plan: %s\n", name.c_str(), error.c_str()); }
        CHECK(plan.has_remote);
        CHECK_EQ(plan.remote_all.format, static_cast<int>(current.get("format").num()));
        CHECK_EQ(plan.remote_all.device, current.get("device").str());
        CHECK_EQ(plan.remote_all.device_name, current.get("deviceName").str());
        CHECK_EQ(plan.remote_all.files.size(), current.get("files").members().size());
        for (const auto &[key, file] : current.get("files").members())
        {
            auto found = plan.remote_all.files.find(key);
            CHECK(found != plan.remote_all.files.end());
            if (found == plan.remote_all.files.end()) { std::printf("  %s: missing %s\n", name.c_str(), key.c_str()); continue; }
            CHECK_EQ(found->second.size, static_cast<uint64_t>(file.get("size").num()));
            CHECK_EQ(found->second.sha256, file.get("sha256").str());
            const Json &stored = expect.get("current").get("storedSize").get(key);
            if (stored.is_number()) { CHECK_EQ(found->second.stored, static_cast<uint64_t>(stored.num())); }
        }
        // A device with nothing pulls, and what it ends up with is the plain file, byte for byte (by hash).
        CHECK(plan.action == Action::Pull);
        Outcome outcome = reader.syncer.apply(expect.get("game").str(), reader.slots, plan);
        CHECK(outcome.ok);
        if (!outcome.ok) { std::printf("  %s: pull: %s\n", name.c_str(), outcome.message.c_str()); }
        for (const auto &[key, file] : current.get("files").members())
        {
            std::string data;
            const std::string path = key.substr(key.find('/') + 1);   // "saves/<path>": the slot is "saves"
            CHECK(reader.local.read("/saves", path, data));
            CHECK_EQ(data.size(), static_cast<size_t>(file.get("size").num()));
            CHECK_EQ(sha256_hex(data), file.get("sha256").str());
        }
    }

    void check_backups(const std::string &name, const fs::path &dir, const Json &expect)
    {
        if (!expect.get("backups").is_array()) { return; }
        Reader reader(dir, "reader-1", "Reader");
        const std::string game = expect.get("game").str();
        const auto listed = reader.syncer.list_backups(game);   // newest first
        const auto &want = expect.get("backups").items();
        CHECK_EQ(listed.size(), want.size());
        for (size_t i = 0; i < want.size() && i < listed.size(); ++i)
        {
            CHECK_EQ(listed[i].name, want[i].get("name").str());
            CHECK_EQ(listed[i].kind, want[i].get("kind").str());
            CHECK_EQ(listed[i].device, want[i].get("deviceName").str());
            CHECK_EQ(listed[i].pinned, want[i].get("pinned").boolean());
            // what the zip holds
            std::map<std::string, std::string> held;
            std::vector<ZipEntryInfo> entries;
            std::string error;
            const std::string path = game_dir(game) + "/backups/" + listed[i].name + ".zip";
            CHECK(zip_list(reader.cloud, path, entries, error));
            std::map<std::string, std::string> content;
            CHECK(zip_extract(reader.cloud, path, entries, &reader.codec, [&](const ZipEntryInfo &entry) {
                ZipDestination dest;
                if (entry.directory) { return dest; }
                std::string *target = &content[entry.name];
                dest.sink = [target](const char *data, size_t size) { target->append(data, size); return true; };
                dest.done = []() { return true; };
                return dest;
            }, error));
            CHECK_EQ(content.size(), want[i].get("entries").members().size());
            for (const auto &[entry, hash] : want[i].get("entries").members())
            {
                CHECK(content.count(entry) == 1);
                if (content.count(entry)) { CHECK_EQ(sha256_hex(content[entry]), hash.str()); }
            }
        }
        (void)name;
    }

    void check_lock(const fs::path &dir, const Json &expect)
    {
        if (!expect.get("lock").is_object()) { return; }
        const std::string game = expect.get("game").str();
        const double since = parse_time(expect.get("lock").get("since").str());
        CHECK(since > 0);
        for (const Json &check : expect.get("lockChecks").items())
        {
            Reader reader(dir, check.get("device").str(), "Reader");
            reader.clock.time = since + check.get("atHoursAfterSince").num() * 3600.0;
            Lock lock;
            const bool blocked = reader.syncer.lock_elsewhere(game, lock);
            CHECK_EQ(blocked, check.get("blocked").boolean());
            if (blocked) { CHECK_EQ(lock.device, expect.get("lock").get("device").str()); CHECK_EQ(lock.device_name, expect.get("lock").get("deviceName").str()); }
        }
    }

    void check_first_sync(const fs::path &dir)
    {
        Json scenarios;
        if (!fs::exists(dir / "first-sync.json") || !read_json(dir / "first-sync.json", scenarios)) { return; }
        for (const Json &scenario : scenarios.get("scenarios").items())
        {
            Reader reader(dir, "reader-1", "Reader");
            for (const auto &[key, text] : scenario.get("local").members()) { reader.local.put("/saves", key.substr(key.find('/') + 1), text.str()); }
            Plan plan;
            std::string error;
            CHECK(reader.syncer.plan("game1", reader.slots, plan, error));
            const std::string got = action_name(plan.action);
            CHECK_EQ(got, scenario.get("action").str());
            if (got != scenario.get("action").str()) { std::printf("  first sync, %s: we say %s, Carryover says %s\n", scenario.get("what").str().c_str(), got.c_str(), scenario.get("action").str().c_str()); }
        }
    }

    void check_library(const fs::path &dir, const Json &expect)
    {
        const Json &want = expect.get("library");
        if (!want.is_object()) { return; }
        const std::string text = slurp(dir / "cloud" / "library.json");
        Library library;
        std::string error;
        CHECK(Library::parse(text, library, error));
        CHECK_EQ(library.read_only(), want.get("readOnly").boolean());
        const auto games = library.games();
        CHECK_EQ(games.size(), want.get("games").items().size());
        for (const Json &g : want.get("games").items())
        {
            GameInfo info;
            CHECK(library.game(g.get("id").str(), info));
            CHECK_EQ(info.name, g.get("name").str());
            CHECK_EQ(info.store_app_id, g.get("storeAppId").str());
            std::vector<std::string> keys;
            for (const SlotInfo &slot : info.slots) { keys.push_back(slot.key); }
            std::vector<std::string> wantKeys;
            for (const Json &k : g.get("slots").items()) { wantKeys.push_back(k.str()); }
            CHECK(keys == wantKeys);
            for (const auto &[deviceId, device] : g.get("devices").members())
            {
                std::map<std::string, std::string> paths;
                for (const auto &[slot, path] : device.get("paths").members()) { paths[slot] = path.str(); }
                CHECK(library.device_paths(info.id, deviceId, "") == paths);
                LaunchConfig game, emulator;
                CHECK(library.launch_settings(info.id, deviceId, "", game, emulator));
                CHECK_EQ(game.exe, device.get("exe").str());
                CHECK_EQ(game.args, device.get("args").str());
                CHECK_EQ(game.work_dir, device.get("workDir").str());
                std::map<std::string, std::string> env;
                for (const auto &[k, v] : device.get("env").members()) { env[k] = v.str(); }
                CHECK(game.env == env);
            }
        }
        // The Devices page: who is listed, in what order, with what name, platform, last change and counts.
        const auto devices = library.devices();
        CHECK_EQ(devices.size(), want.get("devices").items().size());
        for (size_t i = 0; i < want.get("devices").items().size() && i < devices.size(); ++i)
        {
            const Json &d = want.get("devices").items()[i];
            CHECK_EQ(devices[i].id, d.get("id").str());
            CHECK_EQ(devices[i].name, d.get("name").str());
            CHECK_EQ(devices[i].platform, d.get("platform").str());
            CHECK_EQ(static_cast<long long>(devices[i].last_seen), static_cast<long long>(parse_time(d.get("lastSeen").str())));
            CHECK_EQ(devices[i].games, static_cast<int>(d.get("games").num()));
            CHECK_EQ(devices[i].emulators, static_cast<int>(d.get("emulators").num()));
        }
        // The trash: what Carryover lists as restorable, newest deletion first, with when it is deleted and when it expires.
        if (want.has("trash"))
        {
            const auto trash = library.trash();
            CHECK_EQ(trash.size(), want.get("trash").items().size());
            for (size_t i = 0; i < want.get("trash").items().size() && i < trash.size(); ++i)
            {
                const Json &t = want.get("trash").items()[i];
                CHECK_EQ(trash[i].id, t.get("id").str());
                CHECK_EQ(trash[i].name, t.get("name").str());
                CHECK_EQ(static_cast<long long>(trash[i].deleted_at), static_cast<long long>(parse_time(t.get("deletedAt").str())));
                CHECK_EQ(static_cast<long long>(trash[i].expires_at), static_cast<long long>(parse_time(t.get("expiresAt").str())));
            }
            // After our expiry runs at the same moment as Carryover's, the same games are left in the trash.
            if (want.has("trashAfterExpiry"))
            {
                std::string e;
                library.expire_trash(want.get("now").str(), e);
                const auto left = library.trash();
                CHECK_EQ(left.size(), want.get("trashAfterExpiry").items().size());
                for (size_t i = 0; i < want.get("trashAfterExpiry").items().size() && i < left.size(); ++i) { CHECK_EQ(left[i].id, want.get("trashAfterExpiry").items()[i].get("id").str()); }
            }
        }
        // A catalog from a newer Carryover is never changed: not by a registration, not by anything else.
        if (want.get("readOnly").boolean())
        {
            MemoryFiles disk;
            load_cloud(dir, disk);
            FolderCloud cloud(disk, "/cloud");
            std::string before, after, err;
            cloud.read("library.json", before);
            const bool changed = update_library(cloud, [](Library &lib, std::string &e) { return lib.ensure_native_slot("11111111-1111-4111-8111-111111111111", SlotInfo{"extra", "Extra", {}, {}}, "2026-12-17T10:00:00.000Z", e); }, err);
            cloud.read("library.json", after);
            CHECK(!changed);
            CHECK(before == after);
            CHECK(before == text);
        }
    }
}

void test_fixtures()
{
    std::printf("fixtures\n");
    const std::string CASES = cases_dir();
    CHECK(fs::exists(CASES));
    if (!fs::exists(CASES)) { return; }
    std::vector<fs::path> dirs;
    for (const auto &entry : fs::directory_iterator(CASES)) { if (entry.is_directory()) { dirs.push_back(entry.path()); } }
    std::sort(dirs.begin(), dirs.end());
    CHECK(dirs.size() >= 7);
    for (const fs::path &dir : dirs)
    {
        const std::string name = dir.filename().string();
        Json expect;
        CHECK(read_json(dir / "expect.json", expect));
        check_current(name, dir, expect);
        check_backups(name, dir, expect);
        check_lock(dir, expect);
        check_first_sync(dir);
        check_library(dir, expect);
    }
}
