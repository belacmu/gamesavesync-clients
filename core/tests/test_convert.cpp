#include "gss/recipe.hpp"
#include "gss/sync.hpp"
#include "gss/transform.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <memory>

using namespace gss;

namespace
{
    // The Stardew shape: the Switch keeps the farm file zlib-compressed, the PC keeps it as plain XML.
    const char *RECIPE = R"({"schema":1,"id":"farm","name":"Farm Game","locations":[
        {"id":"switch-dump","platform":"switch","paths":["/dump"],"include":["*/*"],"exclude":["*_old"]},
        {"id":"mac","platform":"mac","paths":["/saves"],"include":["*/*"],"exclude":["*_old"]},
        {"id":"pc","platform":"windows","paths":["/saves"],"include":["*/*"]}],
      "transforms":[
        {"from":"switch-dump","to":["mac","pc"],"steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
        {"from":["mac","pc"],"to":"switch-dump","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}]})";

    const std::string XML1 = "<?xml version=\"1.0\"?><SaveGame><day>6</day>" + std::string(4000, 'x') + "</SaveGame>";
    const std::string XML2 = "<?xml version=\"1.0\"?><SaveGame><day>7</day>" + std::string(4000, 'y') + "</SaveGame>";

    struct Dev
    {
        MemoryFiles disk;
        FakeClock clock;
        CollectingUi ui;
        ZlibCodec codec;
        FolderCloud cloud;
        Recipe recipe;
        GameTarget target;
        std::unique_ptr<Sync> sync;

        Dev(MemoryFiles &cloudDisk, const std::string &name, const std::string &locationId, bool withCodec = true) : cloud(cloudDisk, "/cloud")
        {
            std::string error;
            parse_recipe(RECIPE, recipe, error);
            target = {&recipe, recipe.find_location(locationId), locationId == "switch-dump" ? "/dump" : "/saves"};
            Settings settings;
            settings.device = name;
            sync            = std::make_unique<Sync>(Adapters{&disk, &cloud, &ui, &clock, withCodec ? &codec : nullptr}, "/config", settings);
        }
        std::string root() { return target.root; }
        std::string pack(const std::string &plain) { std::string z; codec.deflate(plain, z); return z; }
        std::string unpack(const std::string &z) { std::string p; codec.inflate(z, p); return p; }
        std::string load(const std::string &file) { std::string d; disk.read(root(), file, d); return d; }
        Action action() { Plan p; std::string e; sync->plan(target, p, e); return p.action; }
        Outcome go(Resolution r = Resolution::Skip) { Plan p; std::string e; sync->plan(target, p, e); return sync->execute(target, p, r); }
    };
}

void test_transform_steps()
{
    ZlibCodec codec;
    std::string packed;
    codec.deflate(XML1, packed);
    CHECK(looks_like_zlib(packed));
    CHECK(!looks_like_zlib(XML1));
    CHECK(!looks_like_zlib("<xml"));

    Transform inflate;
    inflate.steps.push_back({"zlib_inflate", {"*/*"}, {"*/SaveGameInfo*"}});
    std::map<std::string, std::string> files{{"F/F", packed}, {"F/SaveGameInfo", "<plain/>"}, {"top.txt", "untouched"}};
    std::vector<std::string> warnings;
    std::string error;
    CHECK(apply_transform(inflate, &codec, files, warnings, error));
    CHECK_EQ(files["F/F"], XML1);
    CHECK_EQ(files["F/SaveGameInfo"], std::string("<plain/>"));          // skipped
    CHECK_EQ(files["top.txt"], std::string("untouched"));                // not matched
    CHECK(warnings.empty());

    // Inflate on a file that is already plain does nothing; one that only looks compressed is kept, with a warning.
    CHECK(apply_transform(inflate, &codec, files, warnings, error));
    CHECK_EQ(files["F/F"], XML1);
    files["F/F"] = std::string("\x78\x9c", 2) + "this is not a deflate stream";
    CHECK(apply_transform(inflate, &codec, files, warnings, error));
    CHECK_EQ(warnings.size(), size_t(1));
    CHECK(files["F/F"].size() > 10);

    Transform deflate;
    deflate.steps.push_back({"zlib_deflate", {"*/*"}, {"*/SaveGameInfo*"}});
    files = {{"F/F", XML1}, {"F/SaveGameInfo", "<plain/>"}};
    CHECK(apply_transform(deflate, &codec, files, warnings, error));
    CHECK(looks_like_zlib(files["F/F"]));
    CHECK(files["F/F"].size() < XML1.size());
    CHECK_EQ(files["F/SaveGameInfo"], std::string("<plain/>"));
    const std::string once = files["F/F"];
    CHECK(apply_transform(deflate, &codec, files, warnings, error));      // idempotent: already compressed
    CHECK_EQ(files["F/F"], once);

    // No codec on this device: a clear refusal, nothing half done.
    files = {{"F/F", XML1}};
    CHECK(!apply_transform(deflate, nullptr, files, warnings, error));
    CHECK(error.find("no compression") != std::string::npos);
    std::map<std::string, std::string> unmatched{{"readme.txt", "x"}};
    CHECK(apply_transform(deflate, nullptr, unmatched, warnings, error)); // nothing matched, so no codec needed
}

void test_recipe_transforms()
{
    Recipe recipe;
    std::string error;
    CHECK(parse_recipe(RECIPE, recipe, error));
    CHECK(recipe.find_transform("switch-dump", "mac") != nullptr);
    CHECK(recipe.find_transform("switch-dump", "pc") != nullptr);
    CHECK(recipe.find_transform("mac", "switch-dump") != nullptr);
    CHECK(recipe.find_transform("mac", "pc") == nullptr);                  // no entry means a straight copy
    CHECK(!parse_recipe(R"({"id":"g","locations":[{"id":"a","platform":"x"}],"transforms":[{"from":"a","to":"nope","steps":[]}]})", recipe, error));
    CHECK(!parse_recipe(R"({"id":"g","locations":[{"id":"a","platform":"x"},{"id":"b","platform":"y"}],"transforms":[{"from":"a","to":"b","steps":[{"op":"rm -rf"}]}]})", recipe, error));
}

void test_sync_with_conversion()
{
    MemoryFiles cloud;
    Dev sw(cloud, "Switch", "switch-dump"), mac(cloud, "Macbook", "mac");

    // The Switch holds the compressed farm file, plus settings that are not part of the save.
    sw.disk.put("/dump", "Farm_1/Farm_1", sw.pack(XML1));
    sw.disk.put("/dump", "Farm_1/SaveGameInfo", "<Farmer>Crab</Farmer>");
    sw.disk.put("/dump", "startup_preferences", "settings, never synced");
    sw.disk.put("/dump", "Farm_1/Farm_1_old", "old backup, excluded");
    CHECK(sw.go().ok);

    Outcome out = mac.go();
    CHECK(out.ok && out.changed_local);
    CHECK_EQ(mac.load("Farm_1/Farm_1"), XML1);                              // converted to plain XML for the Mac
    CHECK_EQ(mac.load("Farm_1/SaveGameInfo"), std::string("<Farmer>Crab</Farmer>"));
    std::string ignored;
    CHECK(!mac.disk.read("/saves", "startup_preferences", ignored));       // settings stayed on the Switch
    CHECK(!mac.disk.read("/saves", "Farm_1/Farm_1_old", ignored));
    CHECK(out.message.find("converted") != std::string::npos);

    // After converting, nobody sees a phantom change: both are in sync and stay in sync.
    CHECK(mac.action() == Action::InSync);
    CHECK(sw.action() == Action::InSync);
    CHECK(mac.go().ok && sw.go().ok);
    CHECK(mac.action() == Action::InSync);

    // Playing on the Mac changes the plain file; the Switch then receives it converted back to compressed.
    mac.disk.put("/saves", "Farm_1/Farm_1", XML2);
    CHECK(mac.action() == Action::Upload);
    CHECK(mac.go().ok);
    CHECK(sw.action() == Action::Download);
    CHECK(sw.go().ok);
    CHECK(looks_like_zlib(sw.load("Farm_1/Farm_1")));
    CHECK_EQ(sw.unpack(sw.load("Farm_1/Farm_1")), XML2);
    CHECK_EQ(sw.load("startup_preferences"), std::string("settings, never synced"));   // the Switch's own settings were not touched
    CHECK(sw.action() == Action::InSync);
    CHECK(mac.action() == Action::InSync);

    // A real conflict still keeps both: the Switch's compressed save is stored as it was, in its own format.
    sw.disk.put("/dump", "Farm_1/Farm_1", sw.pack(XML1 + "<switch-day/>"));
    mac.disk.put("/saves", "Farm_1/Farm_1", XML2 + "<mac-day/>");
    CHECK(mac.go().ok);
    CHECK(sw.action() == Action::Conflict);
    CHECK(sw.go(Resolution::CloudActive).ok);
    CHECK_EQ(sw.unpack(sw.load("Farm_1/Farm_1")), XML2 + "<mac-day/>");
    std::vector<VersionInfo> versions;
    sw.sync->versions("farm", versions);
    std::string keptName;
    for (const VersionInfo &v : versions) { if (!v.kept_reason.empty() && v.device == "Switch") { keptName = v.name; } }
    CHECK(!keptName.empty());

    // Restoring that kept Switch version on the Mac converts it too.
    CHECK(mac.sync->restore(mac.target, keptName).ok);
    CHECK_EQ(mac.load("Farm_1/Farm_1"), XML1 + "<switch-day/>");
    CHECK(mac.action() == Action::InSync);
    CHECK(sw.go().ok);
    CHECK_EQ(sw.unpack(sw.load("Farm_1/Farm_1")), XML1 + "<switch-day/>");
}

void test_conversion_needs_codec_and_older_state()
{
    MemoryFiles cloud;
    Dev sw(cloud, "Switch", "switch-dump"), mac(cloud, "Macbook", "mac", false);   // this Mac build has no compression
    sw.disk.put("/dump", "Farm_1/Farm_1", sw.pack(XML1));
    CHECK(sw.go().ok);

    Outcome out = mac.go();                                                          // an empty Mac takes the Switch's version
    CHECK(!out.ok);
    CHECK(out.message.find("compression") != std::string::npos);
    std::vector<FileEntry> written;
    mac.disk.list("/saves", written);
    CHECK(written.empty());                                                          // nothing half-written

    // State written by an earlier build held a single fingerprint per game and must keep working.
    MemoryFiles cloud2;
    Dev a(cloud2, "A", "mac"), b(cloud2, "B", "mac");
    a.disk.put("/saves", "G/G", XML1);
    CHECK(a.go().ok);
    CHECK(b.go().ok);
    const std::string fingerprint = b.sync->last_synced("farm");
    CHECK(!fingerprint.empty());
    b.disk.put("/config", "state.json", "{\"synced\":{\"farm\":\"" + fingerprint + "\"}}");
    CHECK(b.action() == Action::InSync);
    b.disk.put("/saves", "G/G", XML2);
    CHECK(b.action() == Action::Upload);
}
