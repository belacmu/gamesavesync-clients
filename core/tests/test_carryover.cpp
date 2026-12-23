// The Carryover cloud layout: can our core read what Carryover writes, write what Carryover reads, and share one cloud folder safely?
// "Their side" in these tests is written separately from the adapter, straight from Carryover's documented layout and its Go struct tags, so
// that a misunderstanding in the adapter is not repeated in the check.
#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/transform.hpp"
#include "test.hpp"
#include "../testsupport/cloudsave.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <algorithm>
#include <cstdint>

using namespace gss;
using namespace gss::carryover;

namespace
{
    // ---- their side ---------------------------------------------------------------------------------------------------
    // A manifest as Carryover's Go code writes it (time.Time becomes RFC 3339 with up to nanoseconds, UTC).
    std::string their_manifest(const std::string &revision, const std::string &device, const std::string &name,
                               const std::vector<std::pair<std::string, std::string>> &files)
    {
        std::string out = "{\n  \"revision\": \"" + revision + "\",\n  \"device\": \"" + device + "\",\n  \"deviceName\": \"" + name +
                          "\",\n  \"time\": \"2026-11-12T18:20:11.482913Z\",\n  \"files\": {\n";
        bool first = true;
        for (const auto &[key, data] : files)
        {
            out += std::string(first ? "" : ",\n") + "    \"" + key + "\": {\"size\": " + std::to_string(data.size()) + ", \"sha256\": \"" + sha256_hex(data) +
                   "\", \"mtime\": \"2026-11-12T18:19:50.123Z\"}";
            first = false;
        }
        return out + "\n  }\n}\n";
    }

    // What their pull checks about a game folder, from the raw JSON: field names and types, the file set, every hash. Returns "" if it would accept it.
    std::string their_verdict(MemoryFiles &cloudDisk, const std::string &game)
    {
        std::string text;
        FolderCloud cloud(cloudDisk, "/cloud");
        if (cloud.read("games/" + game + "/manifest.json", text) != Result::Ok) { return "no manifest.json"; }
        Json json;
        if (!Json::parse(text, json) || !json.is_object()) { return "manifest is not a JSON object"; }
        for (const char *field : {"revision", "device", "deviceName", "time"}) { if (!json.get(field).is_string() || json.get(field).str().empty()) { return std::string("missing string field ") + field; } }
        const std::string rev = json.get("revision").str();
        if (rev.size() != 36 || rev[8] != '-' || rev[13] != '-' || rev[18] != '-' || rev[23] != '-') { return "revision is not a UUID"; }
        if (parse_time(json.get("time").str()) < 0) { return "time is not RFC 3339"; }
        if (!json.get("files").is_object()) { return "files is not an object"; }
        size_t counted = 0;
        for (const auto &[key, entry] : json.get("files").members())
        {
            if (!entry.get("size").is_number() || !entry.get("sha256").is_string() || entry.get("sha256").str().size() != 64 || !entry.get("mtime").is_string()) { return "bad file entry " + key; }
            if (parse_time(entry.get("mtime").str()) < 0) { return "mtime of " + key + " is not RFC 3339"; }
            bool found = false;
            const std::string data = read_cloud_save(cloudDisk, "/cloud/games/" + game + "/current", key, &found);
            if (!found) { return "listed file missing from current/: " + key; }
            if (data.size() != static_cast<size_t>(entry.get("size").num()) || sha256_hex(data) != entry.get("sha256").str()) { return "file does not match the manifest: " + key; }
            ++counted;
        }
        // Nothing in current/ that the manifest does not list (their push deletes strays, their pull would never fetch them).
        size_t present = 0;
        for (const auto &[path, data] : cloudDisk.data) { (void)data; if (path.compare(0, ("/cloud/games/" + game + "/current/").size(), "/cloud/games/" + game + "/current/") == 0) { ++present; } }
        if (present != counted) { return "current/ holds files the manifest does not list"; }
        return "";
    }

    // A tiny zip reader for checking our backups: central directory, stored entries, CRC.
    uint32_t le16(const std::string &s, size_t at) { return static_cast<unsigned char>(s[at]) | (static_cast<unsigned char>(s[at + 1]) << 8); }
    uint32_t le32(const std::string &s, size_t at) { return le16(s, at) | (le16(s, at + 2) << 16); }
    bool read_zip(const std::string &zip, std::map<std::string, std::string> &out)
    {
        if (zip.size() < 22 || le32(zip, zip.size() - 22) != 0x06054B50) { return false; }
        const size_t count = le16(zip, zip.size() - 22 + 10);
        size_t at = le32(zip, zip.size() - 22 + 16);
        for (size_t i = 0; i < count; ++i)
        {
            if (at + 46 > zip.size() || le32(zip, at) != 0x02014B50) { return false; }
            const uint32_t method = le16(zip, at + 10), crc = le32(zip, at + 16), size = le32(zip, at + 24);
            const size_t nameLen = le16(zip, at + 28), extra = le16(zip, at + 30), comment = le16(zip, at + 32), local = le32(zip, at + 42);
            const std::string name = zip.substr(at + 46, nameLen);
            if (method != 0 || local + 30 > zip.size() || le32(zip, local) != 0x04034B50) { return false; }
            const size_t dataAt = local + 30 + le16(zip, local + 26) + le16(zip, local + 28);
            if (dataAt + size > zip.size()) { return false; }
            const std::string data = zip.substr(dataAt, size);
            // CRC-32 check, computed here independently
            uint32_t c = 0xFFFFFFFFu;
            for (unsigned char byte : data) { c ^= byte; for (int k = 0; k < 8; ++k) { c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; } }
            if ((c ^ 0xFFFFFFFFu) != crc) { return false; }
            out[name] = data;
            at += 46 + nameLen + extra + comment;
        }
        return true;
    }

    // A disk where exactly one write (the Nth) fails and the others work, like a card with one bad moment.
    struct FlakyFiles : MemoryFiles
    {
        int fail_on{0};
        int count{0};
        bool write(const std::string &root, const std::string &path, const std::string &contents) override
        {
            if (fail_on > 0 && ++count == fail_on) { return false; }
            return MemoryFiles::write(root, path, contents);
        }
    };

    // ---- a small world: two devices and one shared cloud folder ---------------------------------------------------------
    struct World
    {
        MemoryFiles cloudDisk, diskB;
        FlakyFiles diskA;
        FakeClock clockA, clockB;
        FolderCloud cloudA{cloudDisk, "/cloud"}, cloudB{cloudDisk, "/cloud"};
        Syncer a{cloudA, diskA, clockA, Device{"dev-a", "Switch"}, "/state", 3};
        Syncer b{cloudB, diskB, clockB, Device{"dev-b", "Steam Deck"}, "/state", 3};
        std::vector<Slot> slotsA{Slot{"saves", "/a/saves", {}, {}}}, slotsB{Slot{"saves", "/b/saves", {}, {}}};
        const std::string game{"stardew"};

        bool sync(Syncer &who, const std::vector<Slot> &slots, Action expect, Resolution res = Resolution::Auto)
        {
            Plan plan; std::string error;
            if (!who.plan(game, slots, plan, error)) { std::printf("    plan failed: %s\n", error.c_str()); return false; }
            if (plan.action != expect) { std::printf("    planned %d, expected %d\n", static_cast<int>(plan.action), static_cast<int>(expect)); return false; }
            const Outcome out = who.apply(game, slots, plan, res);
            if (!out.ok) { std::printf("    apply failed: %s\n", out.message.c_str()); }
            return out.ok;
        }
    };

    std::string read(MemoryFiles &disk, const std::string &root, const std::string &path) { std::string out; disk.read(root, path, out); return out; }
} // namespace

void test_carryover()
{
    // ---- time -------------------------------------------------------------------------------------------------------
    CHECK_EQ(format_time(0, false), std::string("1970-01-01T00:00:00Z"));
    CHECK_EQ(format_time(1763000411.482), std::string("2025-11-13T02:20:11.482Z"));
    CHECK_EQ(parse_time("2025-11-13T02:20:11Z"), 1763000411.0);
    CHECK(parse_time("2025-11-13T02:20:11.482913123Z") > 1763000411.48 && parse_time("2025-11-13T02:20:11.482913123Z") < 1763000411.49);   // Go writes nanoseconds
    CHECK_EQ(parse_time("2025-11-13T04:20:11+02:00"), 1763000411.0);                                                                        // and any zone is understood
    CHECK(parse_time("yesterday") < 0 && parse_time("2025-13-45T00:00:00Z") < 0 && parse_time("2025-11-13T02:20:11") < 0 && parse_time("2025-11-13T02:20:11.Z") < 0);
    CHECK_EQ(parse_time(format_time(1795000123.456)), 1795000123.456);
    CHECK_EQ(backup_name(1763000411.482, "Calebs Switch (dock)", "cloud"), std::string("20251113T022011.482Z_Calebs_Switch_dock_cloud"));
    CHECK_EQ(backup_name(0, "!!!", "manual"), std::string("19700101T000000.000Z_device_manual"));

    // ---- the decision: every row of the three-way table -------------------------------------------------------------
    {
        auto manifest = [](const std::string &revision, const std::vector<std::pair<std::string, std::string>> &files)
        {
            Manifest m; m.revision = revision;
            for (const auto &[key, data] : files) { m.files[key] = FileInfo{data.size(), sha256_hex(data), ""}; }
            return m;
        };
        const Manifest empty = manifest("", {});
        const Manifest v1 = manifest("r1", {{"saves/a", "one"}}), v1again = manifest("r1", {{"saves/a", "one"}});
        const Manifest v2 = manifest("r2", {{"saves/a", "two"}}), v3 = manifest("r3", {{"saves/a", "three"}});
        const Manifest v2samecontent = manifest("r9", {{"saves/a", "two"}});

        // never synced here
        CHECK(decide(empty, nullptr, nullptr) == Action::None);
        CHECK(decide(v1, nullptr, nullptr) == Action::Push);
        CHECK(decide(empty, &v1, nullptr) == Action::Pull);
        CHECK(decide(v1, &v1again, nullptr) == Action::None);
        CHECK(decide(v1, &v2, nullptr) == Action::Conflict);
        // synced before: v1 is what this device last synced
        CHECK(decide(v1, &v1again, &v1) == Action::None);
        CHECK(decide(v2, &v1again, &v1) == Action::Push);       // changed here only
        CHECK(decide(v1, &v2, &v1) == Action::Pull);            // changed in the cloud only
        CHECK(decide(v3, &v2, &v1) == Action::Conflict);        // changed on both sides, differently
        CHECK(decide(v2, &v2samecontent, &v1) == Action::None); // changed on both sides, to the same thing
        CHECK(decide(v1, &v2samecontent, &v1) == Action::Pull);
        CHECK(decide(v2, nullptr, &v1) == Action::Push);        // the cloud lost its saves: put this device's back
        CHECK(decide(empty, nullptr, &v1) == Action::None);
        // the safety rule: a folder that is empty (missing, unmounted) must never erase the cloud
        CHECK(decide(empty, &v1again, &v1) == Action::Conflict);
        CHECK(decide(empty, &v2, &v1) == Action::Conflict);
    }

    // ---- reading what Carryover writes ------------------------------------------------------------------------------
    {
        World w;
        w.cloudDisk.put("/cloud/games/stardew", "manifest.json", their_manifest("0b8c1f0e-5d0e-4b7a-9a52-6d1c8f3e2a10", "deck-1", "Steam Deck",
            {{"saves/Farm_1/Farm_1", "FARM XML"}, {"saves/Farm_1/SaveGameInfo", "<info/>"}, {"config/startup_preferences", "prefs"}}));
        w.cloudDisk.put("/cloud/games/stardew/current/saves/Farm_1", "Farm_1", "FARM XML");
        w.cloudDisk.put("/cloud/games/stardew/current/saves/Farm_1", "SaveGameInfo", "<info/>");
        w.cloudDisk.put("/cloud/games/stardew/current/config", "startup_preferences", "prefs");
        Manifest parsed;
        std::string text;
        w.cloudA.read("games/stardew/manifest.json", text);
        CHECK(parse_manifest(text, parsed));
        CHECK_EQ(parsed.device_name, std::string("Steam Deck"));
        CHECK_EQ(parsed.files.size(), size_t(3));
        CHECK(w.sync(w.a, w.slotsA, Action::Pull));   // a device with no saves takes the cloud's
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm_1/Farm_1"), std::string("FARM XML"));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm_1/SaveGameInfo"), std::string("<info/>"));
        std::string config;
        CHECK(!w.diskA.read("/a/saves", "startup_preferences", config));   // the slot this device does not manage is not its business
        CHECK(w.sync(w.a, w.slotsA, Action::None));
    }

    // ---- writing what Carryover reads, and leaving the slots it does not manage alone ---------------------------------
    {
        World w;
        w.cloudDisk.put("/cloud/games/stardew", "manifest.json", their_manifest("0b8c1f0e-5d0e-4b7a-9a52-6d1c8f3e2a10", "deck-1", "Steam Deck",
            {{"config/startup_preferences", "prefs"}}));
        w.cloudDisk.put("/cloud/games/stardew/current/config", "startup_preferences", "prefs");
        w.diskA.put("/a/saves", "Farm_1/Farm_1", "FARM v1");
        w.diskA.put("/a/saves", "Farm_1/SaveGameInfo", "info v1");
        CHECK(w.sync(w.a, w.slotsA, Action::Conflict));            // never synced here, both sides have different saves: asks, changes nothing
        CHECK_EQ(w.cloudDisk.data.count("/cloud/games/stardew/current/saves/Farm_1/Farm_1"), size_t(0));
        CHECK(w.sync(w.a, w.slotsA, Action::Conflict, Resolution::KeepLocal));
        CHECK_EQ(their_verdict(w.cloudDisk, "stardew"), std::string(""));
        std::string text; Manifest m;
        w.cloudA.read("games/stardew/manifest.json", text);
        CHECK(parse_manifest(text, m));
        CHECK_EQ(m.files.size(), size_t(3));                       // the other slot's file is still listed
        CHECK_EQ(m.device_name, std::string("Switch"));
        CHECK(m.files.count("config/startup_preferences") == 1);
        CHECK_EQ(read(w.cloudDisk, "/cloud/games/stardew/current/config", "startup_preferences"), std::string("prefs"));
    }

    // ---- two devices of ours taking turns ---------------------------------------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        w.diskA.put("/a/saves", "Farm/SaveGameInfo", "info 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK_EQ(their_verdict(w.cloudDisk, "stardew"), std::string(""));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        CHECK_EQ(read(w.diskB, "/b/saves", "Farm/Farm"), std::string("day 1"));
        // B plays on, A comes back
        w.diskB.put("/b/saves", "Farm/Farm", "day 2");
        w.diskB.put("/b/saves", "Farm/New", "a new file");
        w.diskB.remove("/b/saves", "Farm/SaveGameInfo");
        CHECK(w.sync(w.b, w.slotsB, Action::Push));
        CHECK_EQ(their_verdict(w.cloudDisk, "stardew"), std::string(""));
        CHECK(w.sync(w.a, w.slotsA, Action::Pull));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 2"));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/New"), std::string("a new file"));
        std::string gone;
        CHECK(!w.diskA.read("/a/saves", "Farm/SaveGameInfo", gone));   // the deletion followed
        CHECK(w.sync(w.a, w.slotsA, Action::None));
        CHECK(w.sync(w.b, w.slotsB, Action::None));
        // a push that changed the cloud left a backup of what was there before (with cloud backups on); a download one of what the device had
        std::vector<std::string> backups;
        for (const std::string &name : w.a.backups("stardew")) { if (name.size() > 6 && name.compare(name.size() - 6, 6, "_cloud") == 0) { backups.push_back(name); } }
        CHECK_EQ(backups.size(), size_t(1));
        std::map<std::string, std::string> zip;
        CHECK(read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", backups[0] + ".zip"), zip));
        CHECK_EQ(zip["saves/Farm/Farm"], std::string("day 1"));
        CHECK(zip.count("manifest.json") == 1);
        Manifest inZip;
        CHECK(parse_manifest(zip["manifest.json"], inZip) && inZip.files.size() == 2);
    }

    // ---- a conflict: the losing side is kept, whichever the player picks ---------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.diskA.put("/a/saves", "Farm/Farm", "A played");
        w.diskB.put("/b/saves", "Farm/Farm", "B played");
        CHECK(w.sync(w.b, w.slotsB, Action::Push));
        Plan plan; std::string error;
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.action == Action::Conflict);
        // without a choice nothing changes
        const Outcome left = w.a.apply("stardew", w.slotsA, plan);
        CHECK(left.ok && !left.changed_cloud && !left.changed_local);
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("A played"));
        // A keeps its own: B's cloud copy is backed up, unpinned, as Carryover does
        const Outcome keepLocal = w.a.apply("stardew", w.slotsA, plan, Resolution::KeepLocal);
        CHECK(keepLocal.ok && keepLocal.changed_cloud);
        std::vector<std::string> pinned;
        const std::vector<std::string> names = w.a.backups("stardew", &pinned);
        CHECK(pinned.empty());
        auto holds = [&](const std::vector<std::string> &list)
        {
            for (const std::string &name : list) { std::map<std::string, std::string> zip; if (read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", name + ".zip"), zip) && zip["saves/Farm/Farm"] == "B played") { return true; } }
            return false;
        };
        CHECK(holds(names));
        // later pushes prune it like any other (3 kept)
        for (int i = 0; i < 8; ++i) { w.diskA.put("/a/saves", "Farm/Farm", "A " + std::to_string(i)); w.clockA.time += 5; CHECK(w.sync(w.a, w.slotsA, Action::Push)); }
        CHECK_EQ(w.a.backups("stardew").size(), size_t(3));
        CHECK(!holds(w.a.backups("stardew")));
    }
    {
        // with backups off, the cloud saves a conflict replaces are kept as "conflict" backups: the last 5, nothing else pruned
        World w;
        Syncer offA{w.cloudA, w.diskA, w.clockA, Device{"dev-a", "Switch"}, "/state", 0};
        Syncer offB{w.cloudB, w.diskB, w.clockB, Device{"dev-b", "Handheld"}, "/state", 0};
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(offA, w.slotsA, Action::Push));
        CHECK(w.sync(offB, w.slotsB, Action::Pull));
        CHECK(offA.back_up_now("stardew", w.slotsA).ok);
        for (int i = 0; i < 7; ++i)
        {
            w.clockA.time += 100; w.clockB.time += 100;
            w.diskB.put("/b/saves", "Farm/Farm", "B " + std::to_string(i));
            CHECK(w.sync(offB, w.slotsB, Action::Push));
            w.diskA.put("/a/saves", "Farm/Farm", "A " + std::to_string(i));
            Plan plan; std::string error;
            CHECK(offA.plan("stardew", w.slotsA, plan, error) && plan.action == Action::Conflict);
            CHECK(offA.apply("stardew", w.slotsA, plan, Resolution::KeepLocal).ok);
            CHECK(w.sync(offB, w.slotsB, Action::Pull));
        }
        int conflicts = 0, manual = 0, other = 0;
        std::string oldest;
        for (const Syncer::BackupInfo &b : offA.list_backups("stardew"))
        {
            if (b.on_device) { continue; }
            if (b.kind == "conflict") { ++conflicts; oldest = b.name; CHECK(!b.pinned); }
            else if (b.kind == "manual") { ++manual; }
            else { ++other; }
        }
        CHECK_EQ(conflicts, 5);
        CHECK_EQ(manual, 1);
        CHECK_EQ(other, 0);
        std::map<std::string, std::string> zip;
        CHECK(read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", oldest + ".zip"), zip) && zip["saves/Farm/Farm"] == "B 2");
    }
    {
        // "Back up now": this device's saves as a pinned backup of kind "manual"; pin, unpin, delete; and a restore from it
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        const Outcome none = w.b.back_up_now("stardew", w.slotsB);
        CHECK(!none.ok);                                                   // nothing on device B: nothing to back up
        const Outcome made = w.a.back_up_now("stardew", w.slotsA);
        CHECK(made.ok && !made.changed_cloud && !made.changed_local);      // the cloud's saves and this device's are not touched
        std::vector<Syncer::BackupInfo> list = w.a.list_backups("stardew");
        std::string manual;
        for (const Syncer::BackupInfo &b : list) { if (b.kind == "manual") { manual = b.name; CHECK(b.pinned && b.device == "Switch"); } }
        CHECK(!manual.empty());
        std::map<std::string, std::string> zip;
        CHECK(read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", manual + ".zip"), zip) && zip["saves/Farm/Farm"] == "day 1" && zip.count("manifest.json") == 1);
        // many pushes later it is still there (pinned), and a restore puts it back for every device
        for (int i = 0; i < 6; ++i) { w.diskA.put("/a/saves", "Farm/Farm", "day " + std::to_string(i + 2)); w.clockA.time += 5; CHECK(w.sync(w.a, w.slotsA, Action::Push)); }
        bool still = false;
        for (const Syncer::BackupInfo &b : w.a.list_backups("stardew")) { if (b.name == manual) { still = b.pinned; } }
        CHECK(still);
        const Outcome restored = w.a.restore_backup("stardew", w.slotsA, manual);
        CHECK(restored.ok);
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 1"));
        // unpin, then delete (twice: the second finds nothing)
        std::string error;
        CHECK(w.a.set_pinned("stardew", manual, false, error));
        for (const Syncer::BackupInfo &b : w.a.list_backups("stardew")) { if (b.name == manual) { CHECK(!b.pinned); } }
        CHECK(w.a.delete_backup("stardew", manual, error));
        bool gone = true;
        for (const Syncer::BackupInfo &b : w.a.list_backups("stardew")) { if (b.name == manual) { gone = false; } }
        CHECK(gone);
        CHECK(!w.a.delete_backup("stardew", manual, error));
    }
    {
        // "Keep this device's saves" over a cloud that is only newer (not a conflict) replaces saves this device never had: Carryover backs those up too, and so do we
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.diskB.put("/b/saves", "Farm/Farm", "B played");
        w.clockB.time += 5;
        CHECK(w.sync(w.b, w.slotsB, Action::Push));
        Syncer noBackups{w.cloudA, w.diskA, w.clockA, Device{"dev-a", "Switch"}, "/state", 0};   // backups off (Carryover's default)
        Plan plan; std::string error;
        CHECK(noBackups.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.action == Action::Pull);                       // A did not change anything: the cloud is simply newer
        const Outcome forced = noBackups.apply("stardew", w.slotsA, plan, Resolution::KeepLocal);
        CHECK(forced.ok && forced.changed_cloud);
        std::vector<std::string> pinned;
        const std::vector<std::string> names = noBackups.backups("stardew", &pinned);
        bool found = false;
        for (const std::string &name : names)
        {
            std::map<std::string, std::string> zip;
            if (read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", name + ".zip"), zip) && zip["saves/Farm/Farm"] == "B played") { found = true; CHECK(name.find("_conflict") != std::string::npos && pinned.empty()); }
        }
        CHECK(found);
    }
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.diskA.put("/a/saves", "Farm/Farm", "A played");
        w.diskB.put("/b/saves", "Farm/Farm", "B played");
        CHECK(w.sync(w.b, w.slotsB, Action::Push));
        // A takes the cloud's, with cloud backups on: A's own saves are kept as a backup in the cloud, as Carryover does, and nothing is left on A
        CHECK(w.sync(w.a, w.slotsA, Action::Conflict, Resolution::KeepCloud));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("B played"));
        bool kept = false;
        for (const std::string &name : w.a.backups("stardew"))
        {
            std::map<std::string, std::string> zip;
            if (name.size() > 6 && name.compare(name.size() - 6, 6, "_local") == 0 && read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", name + ".zip"), zip) && zip["saves/Farm/Farm"] == "A played") { kept = true; }
        }
        CHECK(kept);
        for (const auto &[path, data] : w.diskA.data) { (void)data; CHECK(path.find("/state/carryover/safety/") != 0 && path.find("/state/carryover/undo/") != 0); }

        // with backups off the same is a safety copy on the device (all of its saves, in a zip), pruned by count like any other, and nothing about it in the cloud
        Syncer noBackups{w.cloudA, w.diskA, w.clockA, Device{"dev-a", "Switch"}, "/state", 0};
        noBackups.set_safety_copies(2);
        // a folder a build before this one kept is left alone
        w.diskA.put("/state", "carryover/safety/stardew/20260101-000000-conflict/saves/Farm/Farm", "old form");
        const size_t before = w.a.backups("stardew").size();
        for (int i = 0; i < 4; ++i)
        {
            w.clockA.time += 100; w.clockB.time += 100;
            w.diskA.put("/a/saves", "Farm/Farm", "A again " + std::to_string(i));
            w.diskB.put("/b/saves", "Farm/Farm", "B again " + std::to_string(i));
            CHECK(w.sync(w.b, w.slotsB, Action::Push));
            Plan plan; std::string error;
            CHECK(noBackups.plan("stardew", w.slotsA, plan, error) && plan.action == Action::Conflict);
            CHECK(noBackups.apply("stardew", w.slotsA, plan, Resolution::KeepCloud).ok);
        }
        std::vector<std::string> copies;
        for (const Syncer::BackupInfo &b : noBackups.list_backups("stardew")) { if (b.on_device) { copies.push_back(b.name); CHECK(b.kind == "safety" && b.device == "Switch" && !b.pinned); } }
        CHECK_EQ(copies.size(), size_t(2));
        std::map<std::string, std::string> copy;
        CHECK(!copies.empty() && read_zip(read(w.diskA, "/state", "carryover/safety/stardew/" + copies[0] + ".zip"), copy) && copy["saves/Farm/Farm"] == "A again 3" && copy.count("manifest.json") == 1);
        CHECK_EQ(read(w.diskA, "/state", "carryover/safety/stardew/20260101-000000-conflict/saves/Farm/Farm"), std::string("old form"));
        CHECK(w.a.backups("stardew").size() >= before);   // (B's pushes back up the cloud; the copies here add nothing to it)
        for (const std::string &name : w.a.backups("stardew")) { CHECK(name.find("_safety") == std::string::npos); }
        if (copies.size() == 2)
        {
            std::string error;
            CHECK(!noBackups.set_pinned("stardew", copies[0], true, error));
            // restoring a copy: this device's saves are backed up in the cloud first, also with backups off; the cloud's were seen here, so they need none
            const size_t cloudBefore = noBackups.backups("stardew").size();
            w.clockA.time += 100;
            const Outcome back = noBackups.restore_backup("stardew", w.slotsA, copies[0]);
            if (!back.ok) { std::printf("    restore copy: %s\n", back.message.c_str()); }
            CHECK(back.ok);
            CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("A again 3"));
            CHECK_EQ(read_cloud_save(w.cloudDisk, "/cloud/games/stardew/current", "saves/Farm/Farm"), std::string("A again 3"));
            CHECK_EQ(noBackups.backups("stardew").size(), cloudBefore + 1);
            CHECK(noBackups.delete_backup("stardew", copies[0], error));
            for (const Syncer::BackupInfo &b : noBackups.list_backups("stardew")) { CHECK(b.name != copies[0]); }
            // and when the cloud holds saves this device never had, those are kept as a "conflict" backup
            w.clockB.time += 500;
            CHECK(w.sync(w.b, w.slotsB, Action::Pull));
            w.diskB.put("/b/saves", "Farm/Farm", "B unseen");
            CHECK(w.sync(w.b, w.slotsB, Action::Push));
            w.clockA.time += 500;
            CHECK(noBackups.restore_backup("stardew", w.slotsA, copies[1]).ok);
            bool kept = false;
            for (const Syncer::BackupInfo &b : noBackups.list_backups("stardew"))
            {
                std::map<std::string, std::string> zip;
                if (b.kind == "conflict" && read_zip(read(w.cloudDisk, "/cloud/games/stardew/backups", b.name + ".zip"), zip) && zip["saves/Farm/Farm"] == "B unseen") { kept = true; CHECK(!b.pinned); }
            }
            CHECK(kept);
        }
    }

    // ---- the folder that vanished must never erase the cloud ----------------------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        for (auto it = w.diskA.data.begin(); it != w.diskA.data.end();) { it = it->first.compare(0, 3, "/a/") == 0 ? w.diskA.data.erase(it) : std::next(it); }   // unmounted, or emptied
        w.diskA.roots.erase("/a/saves");                                                                                                                      // (this device's own records stay)
        Plan plan; std::string error;
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.action == Action::Conflict);
        const Outcome refused = w.a.apply("stardew", w.slotsA, plan, Resolution::KeepLocal);   // "keep this device's saves" with nothing here
        CHECK(!refused.ok);
        CHECK_EQ(their_verdict(w.cloudDisk, "stardew"), std::string(""));
        CHECK_EQ(read_cloud_save(w.cloudDisk, "/cloud/games/stardew/current/saves/Farm", "Farm"), std::string("day 1"));
        CHECK(w.sync(w.a, w.slotsA, Action::Conflict, Resolution::KeepCloud));   // restoring from the cloud is the safe choice
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 1"));
    }

    // ---- another device uploads while this one is syncing -------------------------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.diskA.put("/a/saves", "Farm/Farm", "A day 2");
        Plan plan; std::string error;
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.action == Action::Push);
        w.diskB.put("/b/saves", "Farm/Farm", "B day 2");
        CHECK(w.sync(w.b, w.slotsB, Action::Push));            // B gets in first
        const std::string before = read(w.cloudDisk, "/cloud/games/stardew", "manifest.json");
        const Outcome stale = w.a.apply("stardew", w.slotsA, plan);
        CHECK(!stale.ok);                                       // A's old plan must not stack its files on B's
        CHECK_EQ(read(w.cloudDisk, "/cloud/games/stardew", "manifest.json"), before);
        // planning again now says what it really is
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.action == Action::Conflict);
    }

    // ---- hostile or damaged clouds ----------------------------------------------------------------------------------
    {
        Manifest m;
        const std::string good = their_manifest("r", "d", "n", {{"saves/a", "x"}});
        CHECK(parse_manifest(good, m));
        CHECK(!parse_manifest("not json", m));
        CHECK(!parse_manifest("{\"revision\":\"r\"}", m));                                   // no files object
        CHECK(!parse_manifest(their_manifest("r", "d", "n", {{"../escape/a", "x"}}), m));    // leaves the folder
        CHECK(!parse_manifest(their_manifest("r", "d", "n", {{"saves/../../a", "x"}}), m));
        CHECK(!parse_manifest(their_manifest("r", "d", "n", {{"/abs/a", "x"}}), m));
        CHECK(!parse_manifest(their_manifest("r", "d", "n", {{"noslot", "x"}}), m));         // not "<slot>/<path>"
        CHECK(!parse_manifest("{\"files\":{\"saves/a\":{\"size\":1,\"sha256\":\"abc\",\"mtime\":\"\"}}}", m));   // not a SHA-256
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "mine");
        w.cloudDisk.put("/cloud/games/stardew", "manifest.json", "{ truncated");
        Plan plan; std::string error;
        CHECK(!w.a.plan("stardew", w.slotsA, plan, error));    // a damaged manifest is never taken for "the cloud has nothing"
        CHECK(!error.empty());
        CHECK(!w.a.plan("../x", w.slotsA, plan, error));
        CHECK(!w.a.plan("stardew", {}, plan, error));
    }

    // ---- the cloud's files must match its manifest -------------------------------------------------------------------
    {
        World w;
        w.cloudDisk.put("/cloud/games/stardew", "manifest.json", their_manifest("r1", "deck", "Deck", {{"saves/Farm/Farm", "REAL"}}));
        w.cloudDisk.put("/cloud/games/stardew/current/saves/Farm", "Farm", "HALF-UPLOADED");     // a push that was interrupted
        w.diskA.put("/a/saves", "Farm/Farm", "mine");
        w.diskA.roots.clear(); w.diskA.data.clear();
        CHECK(!w.sync(w.a, w.slotsA, Action::Pull));
        std::string none;
        CHECK(!w.diskA.read("/a/saves", "Farm/Farm", none));   // nothing was written
    }

    // ---- a failing write rolls back ------------------------------------------------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/One", "one v1");
        w.diskA.put("/a/saves", "Farm/Two", "two v1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.diskB.put("/b/saves", "Farm/One", "one v2");
        w.diskB.put("/b/saves", "Farm/Two", "two v2");
        CHECK(w.sync(w.b, w.slotsB, Action::Push));
        w.diskA.count = 0; w.diskA.fail_on = 6;   // two staged files, two safety copies, the first save file, then the second save file fails
        Plan plan; std::string error;
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        const Outcome out = w.a.apply("stardew", w.slotsA, plan);
        CHECK(!out.ok);
        w.diskA.fail_on = 0;
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/One"), std::string("one v1"));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Two"), std::string("two v1"));
        for (const std::string &name : w.a.backups("stardew")) { CHECK(name.find("_local") == std::string::npos); }   // the saves are as they were: no backup of them is left
        CHECK(w.sync(w.a, w.slotsA, Action::Pull));          // and it can simply be tried again
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Two"), std::string("two v2"));
    }

    // ---- locks --------------------------------------------------------------------------------------------------------
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.b.acquire_lock("stardew"));
        Plan plan; std::string error;
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(plan.locked_elsewhere && plan.lock.device_name == "Steam Deck");
        std::string text; Lock lock;
        w.cloudA.read("games/stardew/lock.json", text);
        CHECK(parse_lock(text, lock) && lock.device == "dev-b" && parse_time(lock.since) > 0);
        CHECK(w.a.release_lock("stardew"));                                       // not A's lock: it stays
        CHECK_EQ(w.cloudDisk.data.count("/cloud/games/stardew/lock.json"), size_t(1));
        w.clockA.time += 13 * 3600;                                               // stale after 12 hours
        CHECK(w.a.plan("stardew", w.slotsA, plan, error));
        CHECK(!plan.locked_elsewhere);
        CHECK(w.b.release_lock("stardew"));
        CHECK_EQ(w.cloudDisk.data.count("/cloud/games/stardew/lock.json"), size_t(0));
        CHECK(w.a.release_lock("stardew"));                                       // nothing to release is fine
    }

    // ---- filters --------------------------------------------------------------------------------------------------------
    {
        World w;
        w.slotsA[0].exclude = {"*_old", "*.tmp"};
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        w.diskA.put("/a/saves", "Farm/Farm_old", "backup the game makes");
        w.diskA.put("/a/saves", "Farm/x.tmp", "scratch");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK_EQ(their_verdict(w.cloudDisk, "stardew"), std::string(""));
        CHECK_EQ(w.cloudDisk.data.count("/cloud/games/stardew/current/saves/Farm/Farm_old"), size_t(0));
        w.diskA.put("/a/saves", "Farm/Farm_old", "changed backup");                  // a filtered file changing is not a change
        CHECK(w.sync(w.a, w.slotsA, Action::None));
    }

    // ---- the zip we write is a zip ------------------------------------------------------------------------------------------
    {
        std::map<std::string, std::string> back;
        std::string big(70000, 'x');
        CHECK(read_zip(make_zip({{"manifest.json", "{}"}, {"saves/a b/ü.dat", "umlaut"}, {"saves/empty", ""}, {"saves/big", big}}, 1763000411), back));
        CHECK_EQ(back.size(), size_t(4));
        CHECK_EQ(back["saves/a b/ü.dat"], std::string("umlaut"));
        CHECK_EQ(back["saves/big"], big);
        CHECK(back.count("saves/empty") == 1 && back["saves/empty"].empty());
        std::map<std::string, std::string> none;
        CHECK(read_zip(make_zip({}, 0), none) && none.empty());
    }

    // ---- rclone filter globs (what a Carryover slot's include/exclude mean) -------------------------------------------------------
    {
        CHECK(rclone_glob_match("*_old", "Farm/Farm_old") && rclone_glob_match("*_old", "Farm_old") && !rclone_glob_match("*_old", "Farm/Farm_older"));   // any depth
        CHECK(rclone_glob_match("*.dat", "a/b/c.dat") && !rclone_glob_match("*.dat", "a/b/c.dat.bak"));
        CHECK(rclone_glob_match("/*.sav", "game.sav") && !rclone_glob_match("/*.sav", "dir/game.sav"));                                                 // a leading / anchors
        CHECK(rclone_glob_match("/saves/**", "saves/a/b") && !rclone_glob_match("/saves/**", "other/saves/a"));
        CHECK(rclone_glob_match("saves/**", "other/saves/a/b"));                                                                                       // unanchored: from any folder
        CHECK(rclone_glob_match("*/*", "Farm/Farm") && rclone_glob_match("*/*", "x/Farm/Farm"));                                                       // '*' stops at '/', the pattern floats
        CHECK(!rclone_glob_match("/*/*", "a/b/c") && rclone_glob_match("/*/*", "a/b"));
        CHECK(rclone_glob_match("**.log", "a/b/c.log") && !rclone_glob_match("*.log", "a/b/c.logx"));
        CHECK(rclone_glob_match("{a,b}.txt", "x/a.txt") && rclone_glob_match("{a,b}.txt", "b.txt") && !rclone_glob_match("{a,b}.txt", "c.txt"));
        CHECK(rclone_glob_match("{*.sav,*.srm}", "roms/game.srm") && rclone_glob_match("x{1,{2,3}}", "x3") && !rclone_glob_match("x{1,{2,3}}", "x4"));
        CHECK(rclone_glob_match("[ab]*", "apple") && !rclone_glob_match("[ab]*", "cherry") && rclone_glob_match("[!ab]*", "cherry") && rclone_glob_match("f[0-9]", "f7"));
        CHECK(rclone_glob_match("file?.txt", "file1.txt") && !rclone_glob_match("file?.txt", "file12.txt") && !rclone_glob_match("a?b", "a/b"));
        CHECK(rclone_glob_match("a\\*b", "a*b") && !rclone_glob_match("a\\*b", "axb"));                                                               // escaping
        CHECK(!rclone_glob_match("Farm/", "Farm") && !rclone_glob_match("", "x"));                                                                    // a folder rule never matches a file
        CHECK(rclone_glob_match("{a", "{a") && rclone_glob_match("[abc", "[abc"));                                                                    // unbalanced: literal
        // the filter: excludes win, and with includes only what they list is kept
        CHECK(filter_allows({}, {}, "any/file"));
        CHECK(!filter_allows({}, {"*_old"}, "Farm/Farm_old") && filter_allows({}, {"*_old"}, "Farm/Farm"));
        CHECK(filter_allows({"*.dat"}, {}, "a/x.dat") && !filter_allows({"*.dat"}, {}, "a/x.txt"));
        CHECK(!filter_allows({"*"}, {"*_old"}, "Farm/Farm_old") && filter_allows({"*"}, {"*_old"}, "Farm/Farm"));   // an include that also matches does not undo an exclude
        // hostile patterns cost nothing much
        std::string stars(200, '*');
        CHECK(!rclone_glob_match(stars + "x", std::string(200, 'a')));
        CHECK(!rclone_glob_match("{a,{b,{c,{d,{e,{f,{g,{h,{i,{j,k}}}}}}}}}}x", "zzz"));
    }

    // ---- a device whose save is in another form: Stardew on a Switch (zlib files) next to a PC (plain XML) -------------------------
    {
        const char *RECIPE = R"({"schema":1,"id":"stardew","name":"Stardew Valley","locations":[
            {"id":"switch-save","group":"pc","platform":"switch","paths":["/save"],"include":["*/*"],"exclude":["*_old"]},
            {"id":"pc","platform":"mac","paths":["/pc"],"include":["*/*"],"exclude":["*_old"]}],
          "transforms":[
            {"from":"switch-save","to":"pc","steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
            {"from":"pc","to":"switch-save","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}]})";
        Recipe recipe; std::string error;
        CHECK(parse_recipe(RECIPE, recipe, error));
        ZlibCodec codec;
        auto pack = [&](const std::string &plain) { std::string z; codec.deflate(plain, z); return z; };
        auto unpack = [&](const std::string &z) { std::string p; CHECK(codec.inflate(z, p)); return p; };

        MemoryFiles cloudDisk, pcDisk, switchDisk;
        FolderCloud cloud(cloudDisk, "/cloud");
        FakeClock pcClock, swClock;
        Syncer pcSide(cloud, pcDisk, pcClock, Device{"pc-1", "Desktop"}, "/state", 3);
        Syncer switchSide(cloud, switchDisk, swClock, Device{"sw-1", "Calebs Switch"}, "/state", 3, &codec);
        Slot pcSlot{"saves", "/pc", {}, {"*_old"}};
        Slot swSlot{"saves", "/save", {}, {"*_old"}};
        swSlot.to_cloud = recipe.find_transform("switch-save", "pc");
        swSlot.from_cloud = recipe.find_transform("pc", "switch-save");
        CHECK(swSlot.to_cloud && swSlot.from_cloud);
        const std::vector<Slot> pcSlots{pcSlot}, swSlots{swSlot};
        auto run = [&](Syncer &who, const std::vector<Slot> &slots, Action expect, Resolution res = Resolution::Auto)
        {
            Plan plan; std::string e;
            if (!who.plan("stardew", slots, plan, e)) { std::printf("    plan failed: %s\n", e.c_str()); return false; }
            if (plan.action != expect) { std::printf("    planned %d, expected %d\n", static_cast<int>(plan.action), static_cast<int>(expect)); return false; }
            const Outcome out = who.apply("stardew", slots, plan, res);
            if (!out.ok) { std::printf("    apply failed: %s\n", out.message.c_str()); }
            return out.ok;
        };
        const std::string day6 = "<SaveGame><dayOfMonth>6</dayOfMonth>" + std::string(2000, 'x') + "</SaveGame>";
        const std::string day8 = "<SaveGame><dayOfMonth>8</dayOfMonth>" + std::string(2000, 'y') + "</SaveGame>";

        // The PC plays and uploads plain XML.
        pcDisk.put("/pc", "Farm_1/Farm_1", day6);
        pcDisk.put("/pc", "Farm_1/SaveGameInfo", "<Farmer>info 6</Farmer>");
        pcDisk.put("/pc", "Farm_1/Farm_1_old", "the PC's own backup file");
        CHECK(run(pcSide, pcSlots, Action::Push));
        CHECK_EQ(cloudDisk.data.count("/cloud/games/stardew/current/saves/Farm_1/Farm_1_old"), size_t(0));   // the slot's filter, same on every device
        // The Switch takes it: its files are the Switch form (a zlib stream), SaveGameInfo stays plain.
        CHECK(run(switchSide, swSlots, Action::Pull));
        CHECK(looks_like_zlib(read(switchDisk, "/save", "Farm_1/Farm_1")));
        CHECK_EQ(unpack(read(switchDisk, "/save", "Farm_1/Farm_1")), day6);
        CHECK_EQ(read(switchDisk, "/save", "Farm_1/SaveGameInfo"), std::string("<Farmer>info 6</Farmer>"));
        CHECK_EQ(read(switchDisk, "/save", "Farm_1/Farm_1").size() < day6.size() / 4, true);
        CHECK(run(switchSide, swSlots, Action::None));            // reading it back through the conversion gives the cloud's hash: in sync
        // The Switch plays (writes its own zlib stream) and uploads: the cloud still holds plain XML, which is all the PC ever sees.
        switchDisk.put("/save", "Farm_1/Farm_1", pack(day8));
        switchDisk.put("/save", "Farm_1/SaveGameInfo", "<Farmer>info 8</Farmer>");
        switchDisk.put("/save", "Farm_1/Farm_1_old", pack("the game's own backup, not synced"));
        CHECK(run(switchSide, swSlots, Action::Push));
        CHECK_EQ(read_cloud_save(cloudDisk, "/cloud/games/stardew/current/saves/Farm_1", "Farm_1"), day8);
        CHECK_EQ(their_verdict(cloudDisk, "stardew"), std::string(""));
        CHECK(run(pcSide, pcSlots, Action::Pull));
        CHECK_EQ(read(pcDisk, "/pc", "Farm_1/Farm_1"), day8);
        CHECK_EQ(read(pcDisk, "/pc", "Farm_1/SaveGameInfo"), std::string("<Farmer>info 8</Farmer>"));
        // both played: a conflict, nothing converted or written until the player chooses
        pcDisk.put("/pc", "Farm_1/Farm_1", day6);
        switchDisk.put("/save", "Farm_1/Farm_1", pack(day8 + "more"));
        CHECK(run(pcSide, pcSlots, Action::Push));
        CHECK(run(switchSide, swSlots, Action::Conflict));                                // left alone
        CHECK_EQ(unpack(read(switchDisk, "/save", "Farm_1/Farm_1")), day8 + "more");
        CHECK(run(switchSide, swSlots, Action::Conflict, Resolution::KeepCloud));         // takes the PC's, converted, keeps its own as a backup in the PC's form
        CHECK_EQ(unpack(read(switchDisk, "/save", "Farm_1/Farm_1")), day6);
        bool kept = false;
        for (const std::string &name : switchSide.backups("stardew"))
        {
            std::map<std::string, std::string> zip;
            if (name.find("_local") != std::string::npos && read_zip(read(cloudDisk, "/cloud/games/stardew/backups", name + ".zip"), zip) && zip["saves/Farm_1/Farm_1"] == day8 + "more") { kept = true; }
        }
        CHECK(kept);                                                                      // converted: any device can restore it
        // no codec on a device that needs one: refused, nothing touched
        Syncer noCodec(cloud, switchDisk, swClock, Device{"sw-2", "Other"}, "/state2", 3);
        Plan p2; std::string e2;
        CHECK(!noCodec.plan("stardew", swSlots, p2, e2) && !e2.empty());
        // a file that is not in the Switch form is passed through, never destroyed (assist, don't forbid)
        switchDisk.put("/save", "Farm_2/Farm_2", "plain text, not zlib");
        Plan p3; std::string e3;
        CHECK(switchSide.plan("stardew", swSlots, p3, e3) && p3.local.files.count("saves/Farm_2/Farm_2") == 1);
        CHECK_EQ(p3.local.files.at("saves/Farm_2/Farm_2").sha256, sha256_hex("plain text, not zlib"));
    }

    // ---- with cloud backups off (Carryover's default), a push moves only the changed files, and the outcome says where the time went ----
    {
        World w;
        Syncer off{w.cloudA, w.diskA, w.clockA, Device{"dev-a", "Switch"}, "/state-off", 0};
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        Plan p1; std::string e1;
        CHECK(off.plan("stardew", w.slotsA, p1, e1));
        const Outcome first = off.apply("stardew", w.slotsA, p1, Resolution::Auto);
        CHECK(first.ok && !first.timing.empty() && first.timing.find("files") != std::string::npos);
        w.diskA.put("/a/saves", "Farm/Farm", "day 2");
        Plan p2; std::string e2;
        CHECK(off.plan("stardew", w.slotsA, p2, e2));
        const Outcome second = off.apply("stardew", w.slotsA, p2, Resolution::Auto);
        CHECK(second.ok && second.changed_cloud);
        CHECK(off.backups("stardew").empty());                                              // nothing was copied into a backup first
        CHECK(second.timing.find("backup 0.0 s") != std::string::npos);                      // and the time says so
        // another device pulling the change reports its own timing
        Plan p3; std::string e3;
        CHECK(w.b.plan("stardew", w.slotsB, p3, e3));
        const Outcome pulled = w.b.apply("stardew", w.slotsB, p3, Resolution::Auto);
        CHECK(pulled.ok && pulled.timing.find("download") != std::string::npos);
        CHECK_EQ(read(w.diskB, "/b/saves", "Farm/Farm"), std::string("day 2"));
    }
}

