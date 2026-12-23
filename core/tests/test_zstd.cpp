// Compressed cloud saves: real zstd data unpacks (in plenty of memory and in little), our own frames round-trip, damage is refused, and a folder Carryover
// compressed can be downloaded, uploaded into, backed up and restored without leaving anything in two forms.
#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/zstd.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <algorithm>
#include <cstring>
#include <set>

using namespace gss;
using namespace gss::carryover;

namespace
{
#include "zstd_vectors.inc"

    std::string content(size_t size, uint32_t seed)
    {
        const char *words[] = {"parsnip", "cauliflower", "melon", "blueberry", "pumpkin", "starfruit", "cranberry"};
        uint32_t x = seed;
        std::string out, line = std::string("<item><name>") + words[0] + "</name><stack>1</stack></item>";
        while (out.size() < size)
        {
            x = (x * 1103515245u + 12345u) & 0x7fffffffu;
            if ((x >> 16) % 60 == 0) { line = std::string("<item><name>") + words[(x >> 8) % 7] + "</name><stack>" + std::to_string((x >> 4) % 999) + "</stack></item>"; }
            out += line;
        }
        out.resize(size);
        return out;
    }

    struct Bytes : FileReader
    {
        std::string s; size_t at{0};
        explicit Bytes(std::string v) : s(std::move(v)) {}
        uint64_t size() const override { return s.size(); }
        size_t read(char *b, size_t n) override { n = std::min(n, s.size() - at); std::memcpy(b, s.data() + at, n); at += n; return n; }
    };
    struct Held : Scratch
    {
        std::string data; int *reads;
        explicit Held(int *r) : reads(r) {}
        bool append(const char *d, size_t n) override { data.append(d, n); return true; }
        bool read_at(uint64_t o, char *out, size_t n) override { ++*reads; if (o + n > data.size()) { return false; } std::memcpy(out, data.data() + o, n); return true; }
    };
    struct Into : FileWriter
    {
        std::string *s; explicit Into(std::string *v) : s(v) {}
        bool write(const char *d, size_t n) override { s->append(d, n); return true; }
        bool commit() override { return true; }
        void abort() override { s->clear(); }
    };

    bool unpack(const std::string &packed, std::string &out, size_t memory, int *reads = nullptr, uint64_t most = 1u << 26)
    {
        static int ignored;
        zstd::Options options;
        options.memory = memory;
        options.max_output = most;
        options.scratch = [reads]() { return std::unique_ptr<Scratch>(new Held(reads ? reads : &ignored)); };
        Bytes in(packed);
        out.clear();
        std::string error;
        return zstd::decompress(in, [&](const char *d, size_t n) { out.append(d, n); return true; }, options, error);
    }

    std::string store(const std::string &data)
    {
        std::string out;
        zstd::PackWriter writer(std::make_unique<Into>(&out));
        writer.write(data.data(), data.size());
        writer.commit();
        return out;
    }

    // A compressed folder as Carryover 0.8 leaves it: format 1, every object "<file>.zst".
    void their_compressed_folder(MemoryFiles &disk, const std::string &revision, const std::vector<std::pair<std::string, std::string>> &files)
    {
        std::string json = "{\"format\": 1, \"revision\": \"" + revision + "\", \"device\": \"pc\", \"deviceName\": \"PC\", \"time\": \"2026-12-04T10:00:00Z\", \"files\": {";
        bool first = true;
        std::vector<std::string> stale;
        for (const auto &[path, data] : disk.data) { (void)data; if (path.compare(0, 24, "/cloud/games/g1/current/") == 0) { stale.push_back(path); } }
        for (const std::string &path : stale) { disk.data.erase(path); }
        for (const auto &[key, data] : files)
        {
            const std::string packed = store(data);
            disk.put("/cloud", "games/g1/current/" + key + ".zst", packed);
            json += std::string(first ? "" : ",") + "\"" + key + "\": {\"size\": " + std::to_string(data.size()) + ", \"sha256\": \"" + sha256_hex(data) +
                    "\", \"mtime\": \"2026-12-04T09:59:00.000Z\", \"storedSize\": " + std::to_string(packed.size()) + "}";
            first = false;
        }
        disk.put("/cloud", "games/g1/manifest.json", json + "}}");
    }

    // Every object is "<listed file>.zst" of the listed stored size and unpacks to the listed content; nothing else is there. "" if so.
    std::string folder_verdict(MemoryFiles &disk)
    {
        std::string text;
        if (!disk.read("/cloud", "games/g1/manifest.json", text)) { return "no manifest"; }
        Json json;
        if (!Json::parse(text, json) || json.get("format").num(0) != 1) { return "not format 1"; }
        size_t listed = 0, present = 0;
        for (const auto &[key, entry] : json.get("files").members())
        {
            std::string packed, plain;
            if (!disk.read("/cloud", "games/g1/current/" + key + ".zst", packed)) { return "missing " + key; }
            if (packed.size() != static_cast<size_t>(entry.get("storedSize").num(0))) { return "stored size of " + key; }
            if (!unpack(packed, plain, 8u << 20) || plain.size() != static_cast<size_t>(entry.get("size").num(0)) || sha256_hex(plain) != entry.get("sha256").str()) { return "content of " + key; }
            ++listed;
        }
        for (const auto &[path, data] : disk.data) { (void)data; if (path.compare(0, 24, "/cloud/games/g1/current/") == 0) { ++present; } }
        return present == listed ? "" : "objects the manifest does not list";
    }
}

// A sync that keeps failing must not eat the older backups: each try makes a new one, and pruning only follows a sync that worked (Carryover 0.8.0 fixed the same).
static void backups_survive_failures()
{
    MemoryFiles cloudDisk, disk;
    FakeClock clock;
    FolderCloud cloud(cloudDisk, "/cloud");
    Syncer syncer(cloud, disk, clock, carryover::Device{"a", "A"}, "/state", 2);
    const std::vector<Slot> slots{Slot{"saves", "/saves", {}, {}}};
    auto sync_once = [&](const std::string &content) -> bool
    {
        disk.put("/saves", "Farm/Farm", content);
        clock.time += 60;
        Plan plan;
        std::string error;
        if (!syncer.plan("g1", slots, plan, error)) { std::printf("  plan: %s\n", error.c_str()); return false; }
        const Outcome out = syncer.apply("g1", slots, plan, Resolution::Auto);
        return out.ok;
    };
    for (int round = 0; round < 5; ++round) { CHECK(sync_once("day " + std::to_string(round))); }
    std::vector<std::string> kept = syncer.backups("g1");
    CHECK_EQ(kept.size(), size_t(2));
    int failures = 0;
    for (int stopAfter = 0; stopAfter < 14; ++stopAfter)
    {
        const std::vector<std::string> before = syncer.backups("g1");
        cloudDisk.writes_until_failure = stopAfter;
        const bool ok = sync_once("try " + std::to_string(stopAfter));
        cloudDisk.writes_until_failure = -1;
        const std::vector<std::string> after = syncer.backups("g1");
        if (!ok)
        {
            ++failures;
            for (const std::string &name : before) { CHECK(std::find(after.begin(), after.end(), name) != after.end()); }   // nothing that was there is gone
        }
        else { CHECK(after.size() <= size_t(2)); }                       // a sync that worked prunes as before
    }
    CHECK(failures >= 2);                                                 // the loop really made syncs fail, at different points
    std::printf("  (%d of 14 syncs were cut short)\n", failures);
    CHECK(sync_once("last"));
    CHECK(syncer.backups("g1").size() <= size_t(2));                     // and the next good one catches up
}

// Copies of this device's saves kept on it before a download replaces them: as many as the setting says.
static void safety_copies_follow_the_setting()
{
    for (int wanted : {2, 4})
    {
        MemoryFiles cloudDisk, diskA, diskB;
        FakeClock clock;
        FolderCloud cloud(cloudDisk, "/cloud");
        Syncer a(cloud, diskA, clock, carryover::Device{"a", "A"}, "/state", 0);
        Syncer b(cloud, diskB, clock, carryover::Device{"b", "B"}, "/state", 0);
        b.set_safety_copies(wanted);
        const std::vector<Slot> slots{Slot{"saves", "/saves", {}, {}}};
        auto run = [&](Syncer &who) { Plan plan; std::string error; return who.plan("g1", slots, plan, error) && who.apply("g1", slots, plan, Resolution::Auto).ok; };
        for (int day = 0; day < 8; ++day)
        {
            clock.time += 60;
            diskA.put("/saves", "Farm/Farm", "day " + std::to_string(day));
            CHECK(run(a));
            CHECK(run(b));
        }
        std::set<std::string> copies;
        for (const auto &[path, data] : diskB.data)
        {
            (void)data;
            const std::string base = "/state/carryover/safety/g1/";
            if (path.compare(0, base.size(), base) == 0) { copies.insert(path.substr(base.size(), path.find('/', base.size()) - base.size())); }
        }
        CHECK_EQ(copies.size(), static_cast<size_t>(wanted));
    }
}

void test_zstd()
{
    backups_survive_failures();
    safety_copies_follow_the_setting();
    // data made by the real zstd tool
    {
        std::string out;
        CHECK(unpack(std::string(reinterpret_cast<const char *>(ZSTD_SMALL), sizeof(ZSTD_SMALL)), out, 8u << 20));
        CHECK(out == content(1500, 7));
        const std::string streamed(reinterpret_cast<const char *>(ZSTD_STREAMED), sizeof(ZSTD_STREAMED));
        CHECK(unpack(streamed, out, 8u << 20));
        CHECK(out == content(600000, 11));
        int reads = 0;
        CHECK(unpack(streamed, out, 256u << 10, &reads));            // less memory than the save: the scratch file takes over
        CHECK(out == content(600000, 11));
        CHECK(!unpack(streamed, out, 8u << 20, nullptr, 1000));      // never more than the manifest says
        CHECK(!unpack(streamed.substr(0, streamed.size() - 9), out, 8u << 20));
        CHECK(!unpack("not zstd at all", out, 8u << 20));
        CHECK(!unpack("", out, 8u << 20));
        for (size_t at = 0; at < streamed.size(); at += 97)          // damage: refused or caught later by the hash, never a crash
        {
            std::string bad = streamed;
            bad[at] = static_cast<char>(bad[at] ^ 0x41);
            (void)unpack(bad, out, 256u << 10, nullptr, 700000);
        }
        for (size_t size : {size_t(0), size_t(5), size_t(131072), size_t(131073), size_t(400000)})
        {
            const std::string data = content(size, 3), packed = store(data);
            CHECK(size < 1000 || packed.size() < size / 4);
            CHECK(unpack(packed, out, 8u << 20) && out == data);
        }
    }

    // the compressor, over all kinds of content and written in odd pieces
    {
        uint32_t x = 99;
        auto next = [&]() { x = x * 1664525u + 1013904223u; return x >> 8; };
        for (int round = 0; round < 260; ++round)
        {
            const size_t size = round % 3 == 0 ? next() % 300 : round % 3 == 1 ? next() % 20000 : next() % 260000;
            std::string data;
            const int kind = round % 9, spread = 1 + static_cast<int>(next() % 256);
            while (data.size() < size)
            {
                if (kind == 0) { data += static_cast<char>(next()); }                                                         // noise
                else if (kind == 1) { data += static_cast<char>(next() % static_cast<uint32_t>(spread)); }                    // few symbols
                else if (kind == 2) { data.append(1 + next() % 5000, static_cast<char>(next())); }                            // long runs
                else if (kind == 3) { data += content(1 + next() % 3000, next()); }                                           // text
                else if (kind == 4) { const uint32_t v = next() % 3 ? 0 : next(); data.append(reinterpret_cast<const char *>(&v), 4); }   // mostly empty records
                else if (kind == 5 && data.size() > 100) { const size_t at = next() % (data.size() - 50); data += data.substr(at, 1 + next() % 90); data += static_cast<char>(next()); }   // near and far repeats
                else if (kind == 6) { data += static_cast<char>(__builtin_ctz(next() | 0x10000)); }                           // very uneven shares
                else if (kind == 7) { data += static_cast<char>(200 + next() % 50); if (next() % 9 == 0) { data += std::string(3, 'a'); } }
                else { data += std::to_string(next()) + ","; }
            }
            data.resize(size);
            std::string packed, out;
            zstd::PackWriter writer(std::make_unique<Into>(&packed));
            bool wrote = true;
            for (size_t at = 0; at < size;) { const size_t n = std::min<size_t>(size - at, 1 + next() % 70000); wrote = writer.write(data.data() + at, n) && wrote; at += n; }
            wrote = writer.commit() && wrote;
            CHECK(wrote && packed.size() == writer.stored());
            CHECK(packed.size() <= size + 6 + 3 * (size / (60 * 1024) + 1));                                                    // never more than the plain blocks
            CHECK(unpack(packed, out, 256u << 10) && out == data);
            if (const char *dir = std::getenv("GSS_ZSTD_OUT"))   // for the real zstd tool to check (make zstdpack)
            {
                const std::string base = std::string(dir) + "/" + std::to_string(round);
                for (const auto &[name, text] : {std::pair<std::string, const std::string &>{base, data}, {base + ".zst", packed}}) { if (std::FILE *f = std::fopen(name.c_str(), "wb")) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); } }
            }
        }
    }

    // a plain folder becomes a compressed one the next time its saves change, in full, and not before
    {
        MemoryFiles cloudDisk, disk;
        FakeClock clock;
        FolderCloud cloud(cloudDisk, "/cloud");
        Syncer syncer(cloud, disk, clock, carryover::Device{"sw", "Switch"}, "/state", 0);
        const std::vector<Slot> slots{Slot{"saves", "/saves", {}, {}}};
        auto step = [&]() { Plan plan; std::string error; return syncer.plan("g1", slots, plan, error) && syncer.apply("g1", slots, plan, Resolution::Auto).ok; };
        auto there = [&](const std::string &name) { std::string t; return cloudDisk.read("/cloud", "games/g1/current/" + name, t); };
        auto manifest = [&](const std::function<void(carryover::Manifest &)> &change)
        {
            std::string text; carryover::Manifest m;
            CHECK(cloudDisk.read("/cloud", "games/g1/manifest.json", text) && carryover::parse_manifest(text, m));
            change(m);
            cloudDisk.put("/cloud", "games/g1/manifest.json", carryover::write_manifest(m));
        };
        const std::string one = content(9000, 1), two = content(7000, 2);
        disk.put("/saves", "one", one); disk.put("/saves", "two", two);
        CHECK(step());
        CHECK(there("saves/one.zst") && there("saves/two.zst") && !there("saves/one"));     // a new folder is compressed from the start
        CHECK_EQ(folder_verdict(cloudDisk), std::string());
        // the same folder as an older version left it
        auto plain = [&]()
        {
            cloudDisk.remove("/cloud", "games/g1/current/saves/one.zst"); cloudDisk.remove("/cloud", "games/g1/current/saves/two.zst");
            cloudDisk.put("/cloud", "games/g1/current/saves/one", one); cloudDisk.put("/cloud", "games/g1/current/saves/two", two);
            manifest([](carryover::Manifest &m) { m.format = 0; for (auto &[k, f] : m.files) { (void)k; f.stored = 0; } });
        };
        plain();
        CHECK(step());
        CHECK(there("saves/one") && !there("saves/one.zst"));                               // nothing changed: left as it is
        disk.put("/saves", "one", content(9100, 3));
        CHECK(step());
        CHECK(there("saves/one.zst") && there("saves/two.zst") && !there("saves/one") && !there("saves/two"));
        CHECK_EQ(folder_verdict(cloudDisk), std::string());
        // with a file this device leaves alone in it, the folder keeps its form
        disk.put("/saves", "one", one);
        CHECK(step());
        plain();
        cloudDisk.put("/cloud", "games/g1/current/other/x", "x");
        manifest([](carryover::Manifest &m) { carryover::FileInfo f; f.size = 1; f.sha256 = sha256_hex("x"); m.files["other/x"] = f; });
        disk.put("/saves", "one", content(9200, 4));
        CHECK(step());
        CHECK(there("saves/one") && !there("saves/one.zst") && there("other/x"));
    }

    // a folder Carryover compressed
    {
        MemoryFiles cloudDisk, disk;
        FakeClock clock;
        ZlibCodec codec;
        FolderCloud cloud(cloudDisk, "/cloud");
        Syncer syncer(cloud, disk, clock, carryover::Device{"sw", "Switch"}, "/state", 3, &codec);
        const std::vector<Slot> slots{Slot{"saves", "/saves", {}, {}}};
        const std::string farm = content(300000, 5), other = content(5000, 9);
        their_compressed_folder(cloudDisk, "11111111-1111-4111-8111-111111111111", {{"saves/Farm/Farm", farm}, {"saves/Farm/Info", "<info>pc</info>"}, {"extra/Other", other}});

        Plan plan;
        std::string error;
        CHECK(syncer.plan("g1", slots, plan, error));
        CHECK(plan.action == Action::Pull);
        Outcome done = syncer.apply("g1", slots, plan, Resolution::Auto);
        CHECK(done.ok);
        std::string got;
        CHECK(disk.read("/saves", "Farm/Farm", got) && got == farm);
        CHECK(disk.read("/saves", "Farm/Info", got) && got == "<info>pc</info>");
        CHECK(syncer.plan("g1", slots, plan, error) && plan.action == Action::None);

        // our upload keeps the folder compressed, and the location we do not have stays
        disk.put("/saves", "Farm/Farm", content(310000, 6));
        disk.put("/saves", "Farm/New", "new here");
        disk.remove("/saves", "Farm/Info");
        CHECK(syncer.plan("g1", slots, plan, error) && plan.action == Action::Push);
        done = syncer.apply("g1", slots, plan, Resolution::Auto);
        CHECK(done.ok);
        CHECK_EQ(folder_verdict(cloudDisk), std::string());
        std::string packed, plain;
        CHECK(cloudDisk.read("/cloud", "games/g1/current/extra/Other.zst", packed) && unpack(packed, plain, 8u << 20) && plain == other);
        CHECK(syncer.plan("g1", slots, plan, error) && plan.action == Action::None);

        // the backup taken before that upload holds plain files and can be put back
        const std::vector<Syncer::BackupInfo> backups = syncer.list_backups("g1");
        CHECK(!backups.empty());
        if (!backups.empty())
        {
            clock.time += 60;
            done = syncer.restore_backup("g1", slots, backups.front().name);
            CHECK(done.ok);
            CHECK(disk.read("/saves", "Farm/Farm", got) && got == farm);
            CHECK_EQ(folder_verdict(cloudDisk), std::string());
        }

        // a damaged object changes nothing here
        their_compressed_folder(cloudDisk, "22222222-2222-4222-8222-222222222222", {{"saves/Farm/Farm", content(2000, 12)}});
        cloudDisk.put("/cloud", "games/g1/current/saves/Farm/Farm.zst", "garbage");
        CHECK(syncer.plan("g1", slots, plan, error) && plan.action == Action::Pull);
        done = syncer.apply("g1", slots, plan, Resolution::Auto);
        CHECK(!done.ok);
        CHECK(disk.read("/saves", "Farm/Farm", got) && got == farm);

        // a form newer than we know is not guessed at
        std::string manifest;
        cloudDisk.read("/cloud", "games/g1/manifest.json", manifest);
        manifest.replace(manifest.find("\"format\": 1"), 11, "\"format\": 2");
        cloudDisk.put("/cloud", "games/g1/manifest.json", manifest);
        CHECK(!syncer.plan("g1", slots, plan, error));
    }
}
