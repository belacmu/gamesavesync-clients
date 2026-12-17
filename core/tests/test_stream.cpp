#include "gss/recipe.hpp"
#include "gss/stream.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <memory>

using namespace gss;

namespace
{
    const char *RECIPE = R"({"schema":1,"id":"farm","name":"Farm Game","locations":[
        {"id":"switch-dump","platform":"switch","paths":["/dump"],"include":["*/*"],"exclude":["*_old"]},
        {"id":"mac","platform":"mac","paths":["/saves"],"include":["*/*"],"exclude":["*_old"]}],
      "transforms":[
        {"from":"switch-dump","to":["mac"],"steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
        {"from":["mac"],"to":"switch-dump","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}]})";

    // Compressible but not trivial: it has to cross many 16 KB and 8 KB piece boundaries.
    std::string big_xml(size_t kb)
    {
        std::string out = "<?xml version=\"1.0\"?><SaveGame>";
        unsigned x = 12345;
        while (out.size() < kb * 1024)
        {
            x = x * 1103515245u + 12345u;
            out += "<item id=\"" + std::to_string(x % 997) + "\">" + std::string(x % 40, static_cast<char>('a' + x % 26)) + "</item>";
        }
        return out + "</SaveGame>";
    }

    struct Dev
    {
        MemoryFiles disk;
        FakeClock clock;
        ZlibCodec codec;
        FolderCloud cloud;
        Recipe recipe;
        GameTarget target;
        std::unique_ptr<Sync> sync;
        Dev(MemoryFiles &cloudDisk, const std::string &name, const std::string &loc) : cloud(cloudDisk, "/cloud")
        {
            std::string e;
            parse_recipe(RECIPE, recipe, e);
            target = {&recipe, recipe.find_location(loc), loc == "switch-dump" ? "/dump" : "/saves"};
            Settings st; st.device = name;
            sync = std::make_unique<Sync>(Adapters{&disk, &cloud, nullptr, &clock, &codec}, "/config", st);
        }
        Outcome go() { Plan p; std::string e; sync->plan(target, p, e); return sync->execute(target, p, Resolution::Skip); }
        Action action() { Plan p; std::string e; sync->plan(target, p, e); return p.action; }
        std::string load(const std::string &f) { std::string d; disk.read(target.root, f, d); return d; }
        std::string pack(const std::string &s) { std::string z; codec.deflate(s, z); return z; }
        std::string unpack(const std::string &z) { std::string p; codec.inflate(z, p); return p; }
    };
}

void test_streaming_download()
{
    ZlibCodec codec;
    CHECK(can_stream(&codec, true));
    CHECK(!can_stream(nullptr, false));

    // A big plain save from a Mac reaches a Switch as a compressed farm, byte for byte what the whole-buffer path gives.
    {
        MemoryFiles cloud;
        Dev mac(cloud, "Macbook", "mac"), sw(cloud, "Switch", "switch-dump");
        const std::string xml = big_xml(700);
        mac.disk.put("/saves", "Farm_1/Farm_1", xml);
        mac.disk.put("/saves", "Farm_1/SaveGameInfo", "<info>plain</info>");
        mac.disk.put("/saves", "Farm_1/Farm_1_old", "excluded");
        mac.disk.put("/saves", "Farm_1/empty", "");
        CHECK(mac.go().ok);
        Outcome out = sw.go();
        CHECK(out.ok);
        CHECK(out.changed_local);
        CHECK_EQ(sw.unpack(sw.load("Farm_1/Farm_1")), xml);
        CHECK_EQ(sw.load("Farm_1/SaveGameInfo"), std::string("<info>plain</info>"));   // skipped by the recipe
        CHECK(sw.disk.data.count("/dump/Farm_1/Farm_1_old") == 0);                      // excluded on this location
        CHECK(sw.action() == Action::InSync);
        CHECK(sw.disk.releases >= 1);                                           // the core let go of the root when it was done (a Switch save is unmounted)
        CHECK(sw.disk.reopens >= 1);                                            // the result was read back from storage, not from memory
        // And back: the Switch's compressed farm becomes plain XML on the Mac again.
        sw.disk.put("/dump", "Farm_1/Farm_1", sw.pack(xml + "<more/>"));
        CHECK(sw.go().ok);
        CHECK(mac.go().ok);
        CHECK_EQ(mac.load("Farm_1/Farm_1"), xml + "<more/>");
        CHECK(mac.action() == Action::InSync);
    }

    // A damaged bundle changes nothing: no partial files, local saves as they were.
    {
        MemoryFiles cloud;
        Dev mac(cloud, "Macbook", "mac"), sw(cloud, "Switch", "switch-dump");
        mac.disk.put("/saves", "Farm_1/Farm_1", big_xml(200));
        CHECK(mac.go().ok);
        std::string bundleKey;
        for (const auto &[key, value] : cloud.data) { if (key.find("bundle.zlib") != std::string::npos) { bundleKey = key; } }
        CHECK(!bundleKey.empty());
        std::string &bytes = cloud.data[bundleKey];
        bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 0x55);
        sw.disk.put("/dump", "Farm_1/Farm_1", sw.pack("<old/>"));
        const std::string before = sw.load("Farm_1/Farm_1");
        Outcome out = sw.go();
        CHECK(!out.ok || !out.changed_local);
        CHECK_EQ(sw.load("Farm_1/Farm_1"), before);
        for (const auto &[key, value] : sw.disk.data) { CHECK(key.find(".tmp") == std::string::npos); }
    }

    // A file that is already in the target format is left alone by a conversion step (no double compression).
    {
        MemoryFiles cloud;
        Dev mac(cloud, "Macbook", "mac"), sw(cloud, "Switch", "switch-dump");
        const std::string xml = big_xml(50);
        mac.disk.put("/saves", "Farm_1/Farm_1", mac.pack(xml));   // already zlib on the Mac side (odd, but possible)
        CHECK(mac.go().ok);
        CHECK(sw.go().ok);
        CHECK_EQ(sw.load("Farm_1/Farm_1"), mac.pack(xml));
    }
}
