#include "gss/cloud.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"

#include <memory>

using namespace gss;

namespace
{
    const char *RECIPE = R"({"schema":1,"id":"insaniquarium","name":"Insaniquarium","locations":[
        {"id":"here","platform":"test","paths":["/saves"],"include":["*.dat"]}]})";

    /// One device: its own disk, config folder and clock, sharing the cloud with the others.
    struct Device
    {
        MemoryFiles disk;
        FakeClock clock;
        CollectingUi ui;
        FolderCloud cloud;
        Recipe recipe;
        GameTarget target;
        std::unique_ptr<Sync> sync;

        Device(MemoryFiles &sharedCloudDisk, const std::string &name, int keep = 5) : cloud(sharedCloudDisk, "/cloud")
        {
            std::string error;
            parse_recipe(RECIPE, recipe, error);
            target = {&recipe, recipe.find_location("here"), "/saves"};
            Settings settings;
            settings.device = name;
            settings.keep   = keep;
            sync            = std::make_unique<Sync>(Adapters{&disk, &cloud, &ui, &clock}, "/config", settings);
        }

        void save(const std::string &file, const std::string &data) { disk.put("/saves", file, data); }
        std::string load(const std::string &file) { std::string d; disk.read("/saves", file, d); return d; }

        Outcome go(Resolution resolution = Resolution::Skip, Action *seen = nullptr)
        {
            Plan plan;
            std::string error;
            if (!sync->plan(target, plan, error)) { Outcome o; o.ok = false; o.message = error; return o; }
            if (seen) { *seen = plan.action; }
            return sync->execute(target, plan, resolution);
        }
        Action plan_action()
        {
            Plan plan; std::string error;
            sync->plan(target, plan, error);
            return plan.action;
        }
    };

    int count_versions(Device &d, const std::string &prefix)
    {
        std::vector<VersionInfo> infos;
        d.sync->versions("insaniquarium", infos);
        int n = 0;
        for (const VersionInfo &i : infos) { if (i.name.compare(0, prefix.size(), prefix) == 0) { ++n; } }
        return n;
    }
}

void test_first_sync_and_follow()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook"), sw(cloud, "Switch");
    CHECK(mac.plan_action() == Action::NothingHere);

    mac.save("users.dat", "u1");
    mac.save("user1.dat", "progress-1");
    mac.save("settings.cfg", "not a save");
    Action seen{};
    Outcome out = mac.go(Resolution::Skip, &seen);
    CHECK(out.ok && out.changed_cloud && seen == Action::Upload);
    CHECK(mac.plan_action() == Action::InSync);

    // The other device is empty and takes whatever is newest, whoever made it.
    out = sw.go(Resolution::Skip, &seen);
    CHECK(out.ok && out.changed_local && seen == Action::Download);
    CHECK_EQ(sw.load("user1.dat"), std::string("progress-1"));
    std::string ignored;
    CHECK(!sw.disk.read("/saves", "settings.cfg", ignored));       // settings were never in scope
    CHECK(sw.plan_action() == Action::InSync);

    // And back the other way.
    sw.save("user1.dat", "progress-2");
    CHECK(sw.go().ok);
    CHECK(mac.plan_action() == Action::Download);
    CHECK(mac.go().ok);
    CHECK_EQ(mac.load("user1.dat"), std::string("progress-2"));
}

void test_pruning_per_device()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook", 2), sw(cloud, "Switch", 2);
    mac.save("user1.dat", "v0");
    mac.go();
    sw.go();
    for (int i = 1; i <= 4; ++i) { mac.save("user1.dat", "mac-" + std::to_string(i)); CHECK(mac.go().ok); }
    CHECK(sw.go().ok);                                  // the Switch catches up first, so its next change is not a conflict
    sw.save("user1.dat", "sw-1");
    CHECK(sw.go().ok);

    CHECK_EQ(count_versions(mac, "macbook__"), 2);     // only the last two of the Mac's five uploads
    CHECK_EQ(count_versions(mac, "switch__"), 1);      // the Switch's own history is untouched by the Mac's pruning
    std::vector<VersionInfo> infos;
    mac.sync->versions("insaniquarium", infos);
    int active = 0;
    for (const VersionInfo &i : infos) { if (i.active) { ++active; CHECK(i.name.compare(0, 8, "switch__") == 0); } }
    CHECK_EQ(active, 1);                               // the version the pointer names always exists
}

void test_conflict_keeps_both()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook", 2), sw(cloud, "Switch", 2);
    mac.save("user1.dat", "base");
    mac.go(); sw.go();

    mac.save("user1.dat", "MAC-PROGRESS");
    sw.save("user1.dat", "SWITCH-PROGRESS");
    CHECK(mac.go().ok);                                // the Mac gets there first
    Action seen{};
    Outcome skipped = sw.go(Resolution::Skip, &seen);
    CHECK(seen == Action::Conflict);
    CHECK(skipped.ok && !skipped.changed_local && !skipped.changed_cloud);
    CHECK_EQ(sw.load("user1.dat"), std::string("SWITCH-PROGRESS"));   // no answer: nothing changes

    // Cloud wins: the Switch's own progress must still exist in the cloud afterwards.
    Outcome out = sw.go(Resolution::CloudActive);
    CHECK(out.ok);
    CHECK_EQ(sw.load("user1.dat"), std::string("MAC-PROGRESS"));
    std::vector<VersionInfo> infos;
    sw.sync->versions("insaniquarium", infos);
    bool preserved = false;
    for (const VersionInfo &i : infos) { if (!i.kept_reason.empty() && i.device == "Switch") { preserved = true; } }
    CHECK(preserved);

    // Churn well past the keep limit: the preserved version must survive.
    for (int i = 0; i < 5; ++i) { sw.save("user1.dat", "churn-" + std::to_string(i)); CHECK(sw.go().ok); }
    sw.sync->versions("insaniquarium", infos);
    int keptCount = 0;
    for (const VersionInfo &i : infos) { if (!i.kept_reason.empty()) { ++keptCount; } }
    CHECK(keptCount >= 1);
    CHECK_EQ(count_versions(sw, "switch__"), 3);       // 2 recent + 1 protected

    // Local wins on a second conflict.
    mac.go();                                          // the Mac takes the churned save first
    mac.save("user1.dat", "MAC-2");
    sw.save("user1.dat", "SW-2");
    CHECK(mac.go().ok);
    CHECK(sw.plan_action() == Action::Conflict);
    CHECK(sw.go(Resolution::LocalActive).ok);
    CHECK(mac.plan_action() == Action::Download);
    CHECK(mac.go().ok);
    CHECK_EQ(mac.load("user1.dat"), std::string("SW-2"));
}

void test_restore()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook"), sw(cloud, "Switch");
    mac.save("user1.dat", "one");  mac.go();
    sw.go();
    mac.save("user1.dat", "two");  mac.go();
    mac.save("user1.dat", "three"); mac.go();

    std::vector<VersionInfo> infos;
    mac.sync->versions("insaniquarium", infos);
    CHECK_EQ(infos.size(), size_t(3));
    const std::string first = infos[0].name;

    Outcome out = mac.sync->restore(mac.target, first);
    CHECK(out.ok);
    CHECK_EQ(mac.load("user1.dat"), std::string("one"));
    CHECK(sw.go().ok);                                  // the Switch follows the restore, from the cloud
    CHECK_EQ(sw.load("user1.dat"), std::string("one"));
    CHECK(!mac.sync->restore(mac.target, "nope__nope").ok);
}

void test_failures_leave_things_safe()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook"), sw(cloud, "Switch");
    mac.save("user1.dat", "good");
    mac.go();

    // A write failing halfway through an upload must not move the pointer.
    mac.save("user1.dat", "new");
    mac.save("users.dat", "also new");
    cloud.writes_until_failure = 1;
    Outcome out = mac.go();
    cloud.writes_until_failure = -1;
    CHECK(!out.ok);
    CHECK(sw.go().ok);
    CHECK_EQ(sw.load("user1.dat"), std::string("good"));            // the cloud still serves the last complete version

    // A corrupted cloud file is refused and local saves stay as they were.
    mac.go();                                                       // upload "new" properly
    std::vector<VersionInfo> infos;
    mac.sync->versions("insaniquarium", infos);
    const std::string newest = infos.back().name;
    cloud.data["/cloud/insaniquarium/versions/" + newest + "/user1.dat"] = "tampered";
    sw.save("user1.dat", "device-local-state");
    CHECK(sw.plan_action() != Action::InSync);
    out = sw.go(Resolution::CloudActive);
    CHECK(!out.ok || sw.load("user1.dat") != "tampered");
    CHECK(sw.load("user1.dat") != "tampered");

    // A failing local write leaves a backup and reports the problem.
    MemoryFiles cloud2;
    Device a(cloud2, "A"), b(cloud2, "B");
    a.save("user1.dat", "x"); a.go();
    b.disk.put("/saves", "user1.dat", "old-b");
    b.disk.writes_until_failure = 1;                                // the backup write succeeds, the save write fails
    out = b.go(Resolution::CloudActive);
    CHECK(!out.ok);
}

void test_hostile_cloud_paths()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook"), sw(cloud, "Switch");
    mac.save("user1.dat", "safe");
    mac.go();
    // A manifest that points outside the save root must be refused.
    std::vector<VersionInfo> infos;
    mac.sync->versions("insaniquarium", infos);
    const std::string base = "/cloud/insaniquarium/versions/" + infos[0].name + "/manifest.json";
    Json manifest;
    Json::parse(cloud.data[base], manifest);
    Json files = Json::object();
    files.set("../../etc/evil.dat", "00");
    manifest.set("files", files);
    cloud.data[base] = manifest.dump();
    Outcome out = sw.go();
    CHECK(!out.ok);
    std::string seen;
    CHECK(!sw.disk.read("/saves", "../../etc/evil.dat", seen));
}

void test_backups_pruned_and_state_survives()
{
    MemoryFiles cloud;
    Device mac(cloud, "Macbook", 2), sw(cloud, "Switch", 2);
    mac.save("user1.dat", "v0"); mac.go(); sw.go();
    for (int i = 1; i <= 4; ++i)
    {
        mac.save("user1.dat", "m" + std::to_string(i)); mac.go();
        sw.go();                                                    // each download backs up the previous local copy
    }
    int backups = 0;
    std::string last;
    std::vector<FileEntry> entries;
    sw.disk.list("/config", entries);
    for (const FileEntry &e : entries)
    {
        if (e.path.compare(0, 8, "backups/") != 0) { continue; }
        const std::string stamp = e.path.substr(0, e.path.find('/', 9 + 13));
        if (stamp != last) { ++backups; last = stamp; }
    }
    CHECK(backups <= 2);
    CHECK(backups >= 1);
    CHECK(!sw.sync->last_synced("insaniquarium").empty());
}
