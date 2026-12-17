// The real draft recipes, three devices (Switch, Mac, a Linux handheld), real conversions and conflicts, no hardware.
#include "gss/recipe.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <fstream>
#include <memory>
#include <sstream>

using namespace gss;

namespace
{
    std::string read_recipe(const char *name)
    {
        for (const std::string &base : {std::string("../recipes/draft/"), std::string("recipes/draft/"), std::string("../../recipes/draft/")})
        {
            std::ifstream in(base + name, std::ios::binary);
            if (in) { std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
        }
        return {};
    }

    struct Device
    {
        MemoryFiles disk;
        FakeClock clock;
        ZlibCodec codec;
        FolderCloud cloud;
        Recipe recipe;
        const Location *location{};
        std::string root;
        std::unique_ptr<Sync> sync;

        Device(MemoryFiles &cloudDisk, const std::string &name, const std::string &platform, const std::string &recipeFile) : cloud(cloudDisk, "/cloud")
        {
            std::string error;
            parse_recipe(read_recipe(recipeFile.c_str()), recipe, error);
            const auto here = recipe.for_platform(platform);
            location = here.empty() ? nullptr : here.front();
            root = location ? "/" + name + "/" + location->id : "/none";
            Settings st; st.device = name;
            sync = std::make_unique<Sync>(Adapters{&disk, &cloud, nullptr, &clock, &codec}, "/config/" + name, st);
        }
        GameTarget target() { return {&recipe, location, root}; }
        Outcome go(Resolution r = Resolution::Skip) { Plan p; std::string e; sync->plan(target(), p, e); return sync->execute(target(), p, r); }
        Action action() { Plan p; std::string e; sync->plan(target(), p, e); return p.action; }
        std::string load(const std::string &f) { std::string d; disk.read(root, f, d); return d; }
        void put(const std::string &f, const std::string &d) { disk.put(root, f, d); }
        std::string pack(const std::string &s) { std::string z; codec.deflate(s, z); return z; }
        std::string unpack(const std::string &z) { std::string p; codec.inflate(z, p); return p; }
    };

    std::string farm(int day, size_t kb = 400)
    {
        std::string out = "<?xml version=\"1.0\"?><SaveGame><dayOfMonth>" + std::to_string(day) + "</dayOfMonth><player><name>Espresso</name></player>";
        unsigned x = static_cast<unsigned>(day) * 2654435761u;
        while (out.size() < kb * 1024) { x = x * 1103515245u + 12345u; out += "<tile i=\"" + std::to_string(x % 9973) + "\"/>"; }
        return out + "</SaveGame>";
    }
}

void test_three_devices()
{
    CHECK(!read_recipe("stardew-valley.v1.json").empty());
    CHECK(!read_recipe("insaniquarium.v1.json").empty());

    // ---- the handheld finds a location in both real recipes (Insaniquarium has its own, Stardew uses the Linux family) ----
    {
        Device hand(*std::make_unique<MemoryFiles>(), "Handheld", "knulli", "stardew-valley.v1.json");
        CHECK(hand.location != nullptr);
        CHECK(hand.location && hand.location->platform == "linux");
        Device hand2(*std::make_unique<MemoryFiles>(), "Handheld", "knulli", "insaniquarium.v1.json");
        CHECK(hand2.location && hand2.location->id == "knulli-port");
    }

    // ---- Stardew: Switch (real save data, compressed farm) <-> Mac (plain) <-> handheld (plain) ----
    {
        MemoryFiles cloud;
        Device sw(cloud, "Switch", "switch", "stardew-valley.v1.json");
        Device mac(cloud, "Mac", "mac", "stardew-valley.v1.json");
        Device hand(cloud, "Handheld", "knulli", "stardew-valley.v1.json");
        CHECK(sw.location && sw.location->id == "switch-save");

        const std::string day6 = farm(6), day7 = farm(7), day8 = farm(8);
        sw.put("Espresso_1/Espresso_1", sw.pack(day6));
        sw.put("Espresso_1/SaveGameInfo", "<info day=\"6\"/>");
        sw.put("startup_preferences", "not a save");           // outside the save folders: never synced
        CHECK(sw.go().ok);
        CHECK(mac.go().ok);
        CHECK(hand.go().ok);
        CHECK_EQ(mac.load("Espresso_1/Espresso_1"), day6);                    // inflated for the Mac
        CHECK_EQ(hand.load("Espresso_1/Espresso_1"), day6);                   // and for the handheld
        CHECK_EQ(mac.load("Espresso_1/SaveGameInfo"), std::string("<info day=\"6\"/>"));
        CHECK(mac.disk.data.count(mac.root + "/startup_preferences") == 0);

        // The handheld plays a day; it reaches the Mac and, compressed again, the Switch.
        hand.put("Espresso_1/Espresso_1", day7);
        hand.put("Espresso_1/SaveGameInfo", "<info day=\"7\"/>");
        CHECK(hand.go().ok);
        CHECK(mac.go().ok);
        CHECK(sw.go().ok);
        CHECK_EQ(mac.load("Espresso_1/Espresso_1"), day7);
        CHECK_EQ(sw.unpack(sw.load("Espresso_1/Espresso_1")), day7);
        CHECK(sw.action() == Action::InSync);
        CHECK(mac.action() == Action::InSync);
        CHECK(hand.action() == Action::InSync);

        // The Mac and the handheld both play before syncing: the second one in gets a conflict, nothing is lost.
        mac.put("Espresso_1/Espresso_1", day8);
        hand.put("Espresso_1/Espresso_1", farm(9));
        CHECK(mac.go().ok);
        CHECK(hand.action() == Action::Conflict);
        CHECK(hand.go(Resolution::Skip).ok);                                   // no answer: nothing changes
        CHECK_EQ(hand.load("Espresso_1/Espresso_1"), farm(9));
        CHECK(hand.go(Resolution::LocalActive).ok);                           // the user keeps the handheld's day
        CHECK(sw.go().ok);
        CHECK_EQ(sw.unpack(sw.load("Espresso_1/Espresso_1")), farm(9));
        CHECK(mac.go().ok);
        CHECK_EQ(mac.load("Espresso_1/Espresso_1"), farm(9));
        std::vector<VersionInfo> versions;
        CHECK(mac.sync->versions("stardew-valley", versions));
        bool keptMac = false;
        for (const VersionInfo &v : versions) { if (v.device == "Mac" && !v.kept_reason.empty()) { keptMac = true; } }
        CHECK(keptMac);                                                         // the Mac's day 8 survives on the cloud
    }

    // ---- Insaniquarium: the same bytes everywhere, in all directions ----
    {
        MemoryFiles cloud;
        Device sw(cloud, "Switch", "switch", "insaniquarium.v1.json");
        Device mac(cloud, "Mac", "mac", "insaniquarium.v1.json");
        Device hand(cloud, "Handheld", "knulli", "insaniquarium.v1.json");
        std::string binary;
        for (int i = 0; i < 700; ++i) { binary.push_back(static_cast<char>((i * 37 + 11) % 256)); }
        sw.put("users.dat", binary);
        sw.put("user1.dat", binary + "x");
        sw.put("sim1.dat", "tank");
        sw.put("settings.txt", "not synced");                                   // the recipe only includes *.dat
        CHECK(sw.go().ok);
        CHECK(mac.go().ok);
        CHECK(hand.go().ok);
        CHECK_EQ(mac.load("users.dat"), binary);
        CHECK_EQ(hand.load("user1.dat"), binary + "x");
        CHECK(hand.disk.data.count(hand.root + "/settings.txt") == 0);
        mac.put("sim1.dat", "tank, bigger");
        CHECK(mac.go().ok);
        CHECK(hand.go().ok);
        CHECK(sw.go().ok);
        CHECK_EQ(sw.load("sim1.dat"), std::string("tank, bigger"));
        CHECK_EQ(hand.load("sim1.dat"), std::string("tank, bigger"));
        CHECK(sw.action() == Action::InSync && mac.action() == Action::InSync && hand.action() == Action::InSync);
    }
}
