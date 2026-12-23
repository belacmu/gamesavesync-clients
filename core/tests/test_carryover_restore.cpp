// Restoring from Carryover's backups: reading the zip files (stored, as this core writes them; deflated with data descriptors, as Carryover's Go code writes them),
// and putting a backup back as the game's saves for every device.
#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/zipread.hpp"
#include "test.hpp"
#include "../testsupport/cloudsave.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <zlib.h>

using namespace gss;
using namespace gss::carryover;

namespace
{
    void p16(std::string &s, uint32_t v) { s.push_back(static_cast<char>(v & 0xFF)); s.push_back(static_cast<char>((v >> 8) & 0xFF)); }
    void p32(std::string &s, uint32_t v) { p16(s, v & 0xFFFF); p16(s, v >> 16); }

    // A zip the way Go's archive/zip writes it: each entry deflated, sizes and CRC in a data descriptor after the data, the real sizes in the central directory.
    std::string go_style_zip(const std::vector<std::pair<std::string, std::string>> &entries)
    {
        std::string out, central;
        for (const auto &[name, data] : entries)
        {
            const bool directory = !name.empty() && name.back() == '/';
            std::string packed;
            if (!directory)
            {
                z_stream z{};
                deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
                packed.resize(deflateBound(&z, static_cast<uLong>(data.size())) + 16);
                z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data())); z.avail_in = static_cast<uInt>(data.size());
                z.next_out = reinterpret_cast<Bytef *>(packed.data()); z.avail_out = static_cast<uInt>(packed.size());
                deflate(&z, Z_FINISH);
                packed.resize(z.total_out);
                deflateEnd(&z);
            }
            const uint32_t crc = static_cast<uint32_t>(::crc32(0, reinterpret_cast<const Bytef *>(data.data()), static_cast<uInt>(data.size())));
            const uint32_t offset = static_cast<uint32_t>(out.size());
            const uint32_t method = directory ? 0 : 8;
            p32(out, 0x04034B50); p16(out, 20); p16(out, 0x0808); p16(out, method); p16(out, 0); p16(out, 0x5A21); p32(out, 0); p32(out, 0); p32(out, 0); p16(out, static_cast<uint32_t>(name.size())); p16(out, 0);
            out += name; out += packed;
            p32(out, 0x08074B50); p32(out, crc); p32(out, static_cast<uint32_t>(packed.size())); p32(out, static_cast<uint32_t>(data.size()));
            p32(central, 0x02014B50); p16(central, 20); p16(central, 20); p16(central, 0x0808); p16(central, method); p16(central, 0); p16(central, 0x5A21);
            p32(central, crc); p32(central, static_cast<uint32_t>(packed.size())); p32(central, static_cast<uint32_t>(data.size()));
            p16(central, static_cast<uint32_t>(name.size())); p16(central, 0); p16(central, 0); p16(central, 0); p16(central, 0); p32(central, 0); p32(central, offset);
            central += name;
        }
        const uint32_t dirOffset = static_cast<uint32_t>(out.size());
        out += central;
        p32(out, 0x06054B50); p16(out, 0); p16(out, 0); p16(out, static_cast<uint16_t>(entries.size())); p16(out, static_cast<uint16_t>(entries.size()));
        p32(out, static_cast<uint32_t>(central.size())); p32(out, dirOffset); p16(out, 0);
        return out;
    }

    std::string manifest_of(const std::string &device, const std::vector<std::pair<std::string, std::string>> &files, const std::string &revision = "0b8c1f0e-5d0e-4b7a-9a52-6d1c8f3e2a10")
    {
        Manifest m;
        m.revision = revision; m.device = "dev-x"; m.device_name = device; m.time = "2026-11-10T10:00:00.000Z";
        for (const auto &[key, data] : files) { m.files[key] = FileInfo{data.size(), sha256_hex(data), "2026-11-10T09:59:00.000Z"}; }
        return write_manifest(m);
    }

    std::string read(MemoryFiles &disk, const std::string &root, const std::string &path) { std::string out; disk.read(root, path, out); return out; }

    struct World
    {
        MemoryFiles cloudDisk, diskA, diskB;
        FakeClock clockA, clockB;
        ZlibCodec codec;
        FolderCloud cloudA{cloudDisk, "/cloud"}, cloudB{cloudDisk, "/cloud"};
        Syncer a{cloudA, diskA, clockA, Device{"dev-a", "Switch"}, "/state", 3, &codec};
        Syncer b{cloudB, diskB, clockB, Device{"dev-b", "Steam Deck"}, "/state", 3, &codec};
        std::vector<Slot> slotsA{Slot{"saves", "/a/saves", {}, {}, {}, {}, nullptr, nullptr}}, slotsB{Slot{"saves", "/b/saves", {}, {}, {}, {}, nullptr, nullptr}};
        const std::string game{"stardew"};
        World() { clockA.time = clockB.time = 1795000000; }
        bool sync(Syncer &who, const std::vector<Slot> &slots, Action expect)
        {
            Plan plan; std::string error;
            if (!who.plan(game, slots, plan, error) || plan.action != expect) { std::printf("    planned %d (%s), expected %d\n", static_cast<int>(plan.action), error.c_str(), static_cast<int>(expect)); return false; }
            return who.apply(game, slots, plan).ok;
        }
        std::string cloud_file(const std::string &key) { return read_cloud_save(cloudDisk, "/cloud/games/stardew/current", key); }
        std::string manifest_text() { return read(cloudDisk, "/cloud/games/stardew", "manifest.json"); }
        int safety_copies() { int n = 0; for (const auto &[path, data] : diskA.data) { (void)data; if (path.find("/state/carryover/safety/") == 0) { ++n; } } return n; }
    };
} // namespace

void test_carryover_restore()
{
    // ---- reading zip files ----
    {
        std::string big;
        for (int i = 0; i < 60000; ++i) { big += "line " + std::to_string(i * 7919 % 1000) + "\n"; }   // compressible, several pieces
        const std::vector<std::pair<std::string, std::string>> files{{"manifest.json", "{}"}, {"saves/", ""}, {"saves/Farm/Farm", big}, {"saves/Farm/empty", ""}, {"saves/Farm/Info", "<info/>"}};
        MemoryFiles disk; FolderCloud cloud(disk, "/c"); ZlibCodec codec;
        for (int style = 0; style < 2; ++style)
        {
            const std::string zip = style == 0 ? go_style_zip(files) : make_zip({{"manifest.json", "{}"}, {"saves/Farm/Farm", big}, {"saves/Farm/empty", ""}, {"saves/Farm/Info", "<info/>"}}, 1795000000);
            disk.put("/c", "x.zip", zip);
            std::vector<ZipEntryInfo> entries; std::string error;
            CHECK(zip_list(cloud, "x.zip", entries, error));
            CHECK_EQ(entries.size(), style == 0 ? size_t(5) : size_t(4));
            std::map<std::string, std::string> got;
            std::string current;
            const bool ok = zip_extract(cloud, "x.zip", entries, &codec, [&](const ZipEntryInfo &e) -> ZipDestination
            {
                ZipDestination d;
                d.sink = [&got, name = e.name](const char *data, size_t size) { got[name].append(data, size); return true; };
                d.done = [&got, name = e.name]() { got[name]; return true; };
                return d;
            }, error);
            CHECK(ok);
            CHECK_EQ(got["saves/Farm/Farm"], big);
            CHECK_EQ(got["saves/Farm/Info"], std::string("<info/>"));
            CHECK(got.count("saves/Farm/empty") == 1 && got["saves/Farm/empty"].empty());
            std::string manifest;
            CHECK(zip_read_entry(cloud, "x.zip", entries, &codec, "manifest.json", manifest, error) && manifest == "{}");
        }
        // damage: a flipped byte in the data is caught by the checksum; a file that is not a zip is refused in words
        std::string zip = go_style_zip(files);
        zip[zip.size() / 3] = static_cast<char>(zip[zip.size() / 3] ^ 0x55);
        disk.put("/c", "bad.zip", zip);
        std::vector<ZipEntryInfo> entries; std::string error;
        CHECK(zip_list(cloud, "bad.zip", entries, error));
        CHECK(!zip_extract(cloud, "bad.zip", entries, &codec, [](const ZipEntryInfo &) -> ZipDestination { ZipDestination d; d.sink = [](const char *, size_t) { return true; }; return d; }, error));
        disk.put("/c", "no.zip", "this is not a zip file at all, it is just text that is long enough");
        CHECK(!zip_list(cloud, "no.zip", entries, error) && !error.empty());
        // deflated entries without a codec that can unpack them: said so, not garbage
        disk.put("/c", "x.zip", go_style_zip(files));
        CHECK(zip_list(cloud, "x.zip", entries, error));
        CHECK(!zip_extract(cloud, "x.zip", entries, nullptr, [](const ZipEntryInfo &) -> ZipDestination { ZipDestination d; d.sink = [](const char *, size_t) { return true; }; return d; }, error));
    }

    // ---- restoring one of our own backups ----
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        w.diskA.put("/a/saves", "Farm/Info", "info 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        w.clockA.time += 100;
        w.diskA.put("/a/saves", "Farm/Farm", "day 2");
        w.diskA.put("/a/saves", "Farm/Extra", "only in day 2");
        w.diskA.remove("/a/saves", "Farm/Info");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));        // the cloud's day 1 is backed up
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));

        std::vector<Syncer::BackupInfo> list;
        for (const Syncer::BackupInfo &b : w.a.list_backups("stardew")) { if (b.kind == "cloud") { list.push_back(b); } }   // (a download also backs up what that device had)
        CHECK_EQ(list.size(), size_t(1));
        CHECK(list.size() == 1 && list[0].kind == "cloud" && list[0].device == "Switch" && list[0].time > 1794999999 && list[0].time < 1795000200);
        const std::string wanted = list.empty() ? std::string() : list[0].name;

        // refused: names that are not backups
        CHECK(!w.a.restore_backup("stardew", w.slotsA, "../x").ok);
        CHECK(!w.a.restore_backup("stardew", w.slotsA, "20200101T000000.000Z_nobody_cloud").ok);

        w.clockA.time += 100;
        const std::string before = w.manifest_text();
        const Outcome out = w.a.restore_backup("stardew", w.slotsA, wanted);
        if (!out.ok) { std::printf("    restore: %s\n", out.message.c_str()); }
        CHECK(out.ok);
        CHECK_EQ(w.cloud_file("saves/Farm/Farm"), std::string("day 1"));
        CHECK_EQ(w.cloud_file("saves/Farm/Info"), std::string("info 1"));
        CHECK_EQ(w.cloud_file("saves/Farm/Extra"), std::string(""));            // not in the backup: gone from the cloud
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 1"));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Info"), std::string("info 1"));
        std::string extra;
        CHECK(!w.diskA.read("/a/saves", "Farm/Extra", extra));
        CHECK(w.manifest_text() != before);
        CHECK_EQ(w.safety_copies(), 0);                                          // cloud backups are on: what the device had went to the cloud, not onto it
        bool had = false;
        for (const Syncer::BackupInfo &b : w.a.list_backups("stardew")) { if (b.kind == "local" && b.device == "Switch") { had = true; } }
        CHECK(had);
        // the cloud's day 2 is in a backup of its own, so the restore can be undone; neither it nor the device's is pinned (Carryover pins neither)
        std::vector<std::string> pinned;
        const std::vector<std::string> names = w.a.backups("stardew", &pinned);
        CHECK(names.size() >= 2 && pinned.empty());
        // the other device follows, then both are in step
        CHECK(w.sync(w.b, w.slotsB, Action::Pull));
        CHECK_EQ(read(w.diskB, "/b/saves", "Farm/Farm"), std::string("day 1"));
        CHECK(w.sync(w.a, w.slotsA, Action::None));
        CHECK(w.sync(w.b, w.slotsB, Action::None));
        // undo: restore the backup that holds day 2 (the newest, made by the restore)
        const std::vector<Syncer::BackupInfo> after = w.a.list_backups("stardew");
        CHECK(after.size() >= 2);
        if (after.size() >= 2)
        {
            w.clockA.time += 100;                                                    // (a backup is named by the time it is made)
            const Outcome undo = w.a.restore_backup("stardew", w.slotsA, after[0].name);
            if (!undo.ok) { std::printf("    undo: %s\n", undo.message.c_str()); }
            CHECK(undo.ok);
            CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 2"));
            CHECK_EQ(w.cloud_file("saves/Farm/Extra"), std::string("only in day 2"));
        }
    }

    // ---- a damaged backup changes nothing ----
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "day 1");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        w.clockA.time += 100;
        w.diskA.put("/a/saves", "Farm/Farm", "day 2");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        const std::vector<Syncer::BackupInfo> list = w.a.list_backups("stardew");
        CHECK_EQ(list.size(), size_t(1));
        if (list.size() == 1)
        {
            std::string zip = read(w.cloudDisk, "/cloud/games/stardew/backups", list[0].name + ".zip");
            const size_t at = zip.find("day 1");
            CHECK(at != std::string::npos);
            if (at != std::string::npos) { zip[at] = 'X'; }
            w.cloudDisk.put("/cloud/games/stardew/backups", list[0].name + ".zip", zip);
            const std::string manifest = w.manifest_text();
            const Outcome out = w.a.restore_backup("stardew", w.slotsA, list[0].name);
            CHECK(!out.ok);
            CHECK(out.message.find("Nothing was changed") != std::string::npos);
            CHECK_EQ(w.manifest_text(), manifest);
            CHECK_EQ(w.cloud_file("saves/Farm/Farm"), std::string("day 2"));
            CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("day 2"));
            CHECK_EQ(w.a.backups("stardew").size(), size_t(1));                  // no extra backup was made for a restore that never began
        }
    }

    // ---- a backup made by Carryover's own apps (deflated, data descriptors) ----
    {
        World w;
        w.diskA.put("/a/saves", "Farm/Farm", "today");
        w.diskA.put("/a/saves", "Farm/Stray", "not in the backup");
        CHECK(w.sync(w.a, w.slotsA, Action::Push));
        const std::vector<std::pair<std::string, std::string>> files{{"saves/Farm/Farm", "from the deck"}, {"saves/Farm/Info", "<info>deck</info>"}, {"other/ignored", "a slot this device does not manage"}};
        const std::string name = "20261101T120000.000Z_Steam_Deck_cloud";
        w.cloudDisk.put("/cloud/games/stardew/backups", name + ".zip", go_style_zip({{"manifest.json", manifest_of("Steam Deck", files)}, {"saves/Farm/Farm", files[0].second}, {"saves/Farm/Info", files[1].second}, {"other/ignored", files[2].second}}));
        const std::vector<Syncer::BackupInfo> list = w.a.list_backups("stardew");
        bool listed = false;
        for (const Syncer::BackupInfo &info : list) { if (info.name == name) { listed = info.device == "Steam_Deck" && info.kind == "cloud"; } }
        CHECK(listed);
        w.clockA.time += 100;
        const Outcome out = w.a.restore_backup("stardew", w.slotsA, name);
        if (!out.ok) { std::printf("    restore: %s\n", out.message.c_str()); }
        CHECK(out.ok);
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Farm"), std::string("from the deck"));
        CHECK_EQ(read(w.diskA, "/a/saves", "Farm/Info"), std::string("<info>deck</info>"));
        std::string stray;
        CHECK(!w.diskA.read("/a/saves", "Farm/Stray", stray));
        CHECK_EQ(w.cloud_file("saves/Farm/Info"), std::string("<info>deck</info>"));
        CHECK_EQ(w.cloud_file("other/ignored"), std::string(""));              // the slot this device does not manage was not touched
        CHECK(w.sync(w.a, w.slotsA, Action::None));
    }
}
