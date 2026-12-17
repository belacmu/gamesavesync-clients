#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"

#include <memory>

using namespace gss;

namespace
{
    const char *RECIPE = R"RCP({"schema":1,"id":"g","name":"Game","locations":[{"id":"here","platform":"t","paths":["/s"],"include":["*.dat"]}]})RCP";

    struct Dev
    {
        MemoryFiles disk;
        FakeClock clock;
        FolderCloud cloud;
        Recipe recipe;
        GameTarget target;
        std::unique_ptr<Sync> sync;
        Dev(MemoryFiles &cloudDisk, const std::string &name) : cloud(cloudDisk, "/cloud")
        {
            std::string e;
            parse_recipe(RECIPE, recipe, e);
            target = {&recipe, recipe.find_location("here"), "/s"};
            Settings s;
            s.device = name;
            sync     = std::make_unique<Sync>(Adapters{&disk, &cloud, nullptr, &clock}, "/c", s);
        }
        Probe probe() { Probe p; std::string e; CHECK(sync->probe(target, p, e)); return p; }
        Outcome go() { Plan p; std::string e; sync->plan(target, p, e); return sync->execute(target, p); }
    };
}

void test_probe()
{
    MemoryFiles cloud;
    Dev mac(cloud, "Mac"), sw(cloud, "Switch");

    CHECK(mac.probe().first);                                  // never synced
    mac.disk.put("/s", "a.dat", "one");
    CHECK(mac.probe().needs_sync());
    CHECK(mac.go().ok);

    // After a sync, a probe is quiet and reads no save contents at all.
    const int readsBefore = mac.disk.reads_by_root["/s"];
    Probe quiet = mac.probe();
    CHECK(!quiet.first && !quiet.local_changed && !quiet.cloud_changed && !quiet.needs_sync());
    CHECK_EQ(mac.disk.reads_by_root["/s"], readsBefore);                // the save files themselves were not read

    // A local edit shows up as a local change only.
    mac.disk.put("/s", "a.dat", "two");
    Probe edited = mac.probe();
    CHECK(edited.local_changed && !edited.cloud_changed);
    CHECK(mac.go().ok);
    CHECK(!mac.probe().needs_sync());

    // Touching a file without changing it: the probe notices, the real plan says "in sync", and it goes quiet again.
    mac.disk.put("/s", "a.dat", "two");
    CHECK(mac.probe().local_changed);
    Plan plan; std::string e;
    CHECK(mac.sync->plan(mac.target, plan, e));
    CHECK(plan.action == Action::InSync);
    CHECK(mac.sync->execute(mac.target, plan).ok);
    CHECK(!mac.probe().needs_sync());

    // A change from another device is a cloud change.
    CHECK(sw.go().ok);                                         // the Switch takes the Mac's save
    sw.disk.put("/s", "a.dat", "from the switch");
    CHECK(sw.go().ok);
    Probe remote = mac.probe();
    CHECK(remote.cloud_changed && !remote.local_changed);
    CHECK(mac.go().ok);
    CHECK(!mac.probe().needs_sync());
    CHECK(!sw.probe().needs_sync());

    // The local-only look needs no cloud and reports the signature it saw.
    {
        bool changed = true; std::string sig, err;
        CHECK(mac.sync->local_changed(mac.target, changed, sig, err));
        CHECK(!changed && !sig.empty());
        mac.disk.put("/s", "a.dat", "edited again");
        CHECK(mac.sync->local_changed(mac.target, changed, sig, err));
        CHECK(changed);
        mac.disk.put("/s", "a.dat", "from the switch");   // back to what was synced, but touched
        CHECK(mac.go().ok);
    }

    // Files outside the recipe's scope never wake the probe.
    mac.disk.put("/s", "settings.cfg", "not a save");
    CHECK(!mac.probe().needs_sync());

    // State written before signatures existed: one full look, then quiet.
    Dev old(cloud, "Old");
    old.disk.put("/s", "a.dat", "from the switch");
    CHECK(old.go().ok);
    old.disk.put("/c", "state.json", "{\"synced\":{\"g\":{\"local\":\"" + old.sync->last_synced("g") + "\",\"cloud\":\"" + old.sync->last_synced("g") + "\"}}}");
    CHECK(old.probe().local_changed);
    CHECK(old.go().ok);
    CHECK(!old.probe().needs_sync());

    // A broken cloud answer is an error, not a silent "nothing to do".
    cloud.put("/cloud/g", "latest.json", "not json");
    Probe bad; std::string error;
    CHECK(!mac.sync->probe(mac.target, bad, error));
    CHECK(!error.empty());
}
