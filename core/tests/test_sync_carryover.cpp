// The apps' own engine (gss::Sync) running a game in Carryover's layout. Its own file: sync.hpp and carryover.hpp both have a Manifest, a Plan and an Outcome.
#include "gss/sync.hpp"
#include "gss/transform.hpp"
#include <cstdlib>
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

using namespace gss;

namespace
{
    std::string read(MemoryFiles &disk, const std::string &root, const std::string &path) { std::string out; disk.read(root, path, out); return out; }
}

void test_sync_carryover()
{
    const char *RECIPE = R"({"schema":1,"id":"stardew","name":"Stardew Valley","locations":[
        {"id":"switch-save","group":"pc","platform":"switch","paths":["/save"],"include":["*/*"],"exclude":["*_old"]},
        {"id":"mac-steam","platform":"mac","paths":["/pc"],"include":["*/*"],"exclude":["*_old"]}],
      "transforms":[
        {"from":"switch-save","to":"mac-steam","steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
        {"from":"mac-steam","to":"switch-save","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}],
      "summary":{"file":"*/SaveGameInfo","progress":"millisecondsPlayed","fields":[{"tag":"farmName"},{"tag":"millisecondsPlayed","kind":"hours"}]}})";
    Recipe recipe; std::string error;
    CHECK(parse_recipe(RECIPE, recipe, error));
    ZlibCodec codec;
    MemoryFiles cloudDisk, pcDisk, swDisk;
    FolderCloud cloud(cloudDisk, "/cloud");
    FakeClock pcClock, swClock;
    CarryoverBinding binding;
    binding.key = "0b8c1f0e-5d0e-4b7a-9a52-6d1c8f3e2a10"; binding.slot = "saves"; binding.exclude = {"*_old"}; binding.group = "pc";
    Settings pcSettings; pcSettings.device = "Desktop"; pcSettings.device_id = "pc-1";
    Settings swSettings; swSettings.device = "Calebs Switch"; swSettings.device_id = "sw-1";
    Sync pc(Adapters{&pcDisk, &cloud, nullptr, &pcClock, &codec}, "/cfg-pc", pcSettings);
    Sync sw(Adapters{&swDisk, &cloud, nullptr, &swClock, &codec}, "/cfg-sw", swSettings);
    const GameTarget pcTarget{&recipe, recipe.find_location("mac-steam"), "/pc", &binding};
    const GameTarget swTarget{&recipe, recipe.find_location("switch-save"), "/save", &binding};
    auto info = [](const std::string &farm, long long ms) { return "<Farmer><farmName>" + farm + "</farmName><millisecondsPlayed>" + std::to_string(ms) + "</millisecondsPlayed></Farmer>"; };
    auto pack = [&](const std::string &plain) { std::string z; codec.deflate(plain, z); return z; };
    auto unpack = [&](const std::string &z) { std::string p; codec.inflate(z, p); return p; };
    auto plan_of = [&](Sync &who, const GameTarget &target, Plan &plan) { std::string e; const bool ok = who.plan(target, plan, e); if (!ok) { std::printf("    plan failed: %s\n", e.c_str()); } else if (std::getenv("DEBUG_PLAN")) { std::printf("    plan: action %d, %s | local %zu files, %llu bytes, newest %lld\n", static_cast<int>(plan.action), plan.summary.c_str(), plan.local.files.size(), static_cast<unsigned long long>(plan.local.total_bytes), static_cast<long long>(plan.local.newest_mtime)); } return ok; };

    // nothing anywhere
    Plan plan;
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::NothingHere && plan.carryover != nullptr);

    // a file the recipe leaves out of the sync stays out in this layout too (its location's include is "*/*": a file in the save's top folder is not a save)
    pcDisk.put("/pc", "startup_preferences", "settings that belong to this device");
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::NothingHere && plan.local.files.empty());

    // the PC plays: an upload, with how far the farm has got
    const std::string day6 = "<SaveGame>day 6 " + std::string(3000, 'a') + "</SaveGame>";
    pcDisk.put("/pc", "Farm_1/Farm_1", day6);
    pcDisk.put("/pc", "Farm_1/SaveGameInfo", info("Espresso", 3600000));
    pcDisk.put("/pc", "Farm_1/Farm_1_old", "the game's own backup");
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Upload);
    CHECK_EQ(plan.local.files.size(), size_t(2));                                    // the slot's filter holds
    CHECK(plan.local.files.count("startup_preferences") == 0);
    CHECK(plan.local.files.count("Farm_1/Farm_1") == 1 && plan.local.newest_mtime > 0 && plan.local.total_bytes > 3000);
    CHECK(plan.local_summary.text.find("Espresso") != std::string::npos);
    Outcome out = pc.execute(pcTarget, plan);
    CHECK(out.ok && out.changed_cloud && !out.changed_local);
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::InSync);
    CHECK(!pc.last_synced("stardew").empty());

    // the Switch sees it: who saved it, when, how many files; then takes it, converted
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Download);
    CHECK(plan.has_latest && plan.latest.device == "Desktop" && plan.latest.count == 2 && plan.latest.time >= 1'700'000'000 && !plan.latest.version.empty());
    Probe probe; std::string e;
    CHECK(sw.probe(swTarget, probe, e) && probe.first && probe.cloud_changed && probe.needs_sync());
    out = sw.execute(swTarget, plan);
    CHECK(out.ok && out.changed_local && !out.changed_cloud);
    std::string unwanted;
    CHECK(!swDisk.read("/save", "startup_preferences", unwanted));                 // and it did not travel
    std::string onSwitch;
    CHECK(swDisk.read("/save", "Farm_1/Farm_1", onSwitch) && looks_like_zlib(onSwitch) && unpack(onSwitch) == day6);
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::InSync);
    CHECK(sw.probe(swTarget, probe, e) && !probe.first && !probe.cloud_changed && !probe.local_changed && !probe.needs_sync());
    bool changed = true; std::string signature;
    CHECK(sw.local_changed(swTarget, changed, signature, e) && !changed && !signature.empty());

    // a Sync with no cloud at all can still say whether the files here changed (what the scheduler does between checks)
    Sync swLocal(Adapters{&swDisk, nullptr, nullptr, &swClock, &codec}, "/cfg-sw", swSettings);
    CHECK(swLocal.local_changed(swTarget, changed, signature, e) && !changed);

    // the Switch plays: this device changed, the other did not
    swDisk.put("/save", "Farm_1/Farm_1", pack("<SaveGame>day 8 " + std::string(3000, 'b') + "</SaveGame>"));
    swDisk.put("/save", "Farm_1/SaveGameInfo", info("Espresso", 7200000));
    CHECK(sw.local_changed(swTarget, changed, signature, e) && changed);
    CHECK(sw.probe(swTarget, probe, e) && probe.local_changed && !probe.cloud_changed);
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Upload);
    out = sw.execute(swTarget, plan);
    CHECK(out.ok && out.changed_cloud);
    CHECK(pc.probe(pcTarget, probe, e) && probe.cloud_changed && !probe.local_changed);
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Download && plan.latest.device == "Calebs Switch");
    CHECK(pc.execute(pcTarget, plan).ok);
    std::string onPc;
    CHECK(pcDisk.read("/pc", "Farm_1/Farm_1", onPc) && onPc.find("day 8") != std::string::npos && !looks_like_zlib(onPc));

    // both play: a conflict; skipping changes nothing, then the player picks each way
    pcDisk.put("/pc", "Farm_1/Farm_1", "<SaveGame>pc day 9</SaveGame>");
    swDisk.put("/save", "Farm_1/Farm_1", pack("<SaveGame>switch day 9</SaveGame>"));
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Upload);
    CHECK(pc.execute(pcTarget, plan).ok);
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Conflict && plan.has_latest);
    out = sw.execute(swTarget, plan, Resolution::Skip);
    CHECK(out.ok && !out.changed_local && !out.changed_cloud);
    CHECK_EQ(unpack(read(swDisk, "/save", "Farm_1/Farm_1")), std::string("<SaveGame>switch day 9</SaveGame>"));
    out = sw.execute(swTarget, plan, Resolution::LocalActive);                       // keep the Switch's: the PC's copy goes to a backup
    CHECK(out.ok && out.changed_cloud);
    bool keptCloud = false;
    for (const auto &[path, data] : cloudDisk.data) { (void)data; if (path.find("/cloud/games/" + binding.key + "/backups/") == 0 && path.find("_cloud.zip") != std::string::npos) { keptCloud = true; } }
    CHECK(keptCloud);
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Download);
    CHECK(pc.execute(pcTarget, plan).ok);
    CHECK_EQ(read(pcDisk, "/pc", "Farm_1/Farm_1"), std::string("<SaveGame>switch day 9</SaveGame>"));
    pcDisk.put("/pc", "Farm_1/Farm_1", "<SaveGame>pc day 10</SaveGame>");
    swDisk.put("/save", "Farm_1/Farm_1", pack("<SaveGame>switch day 10</SaveGame>"));
    CHECK(plan_of(pc, pcTarget, plan) && pc.execute(pcTarget, plan).ok);
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Conflict);
    out = sw.execute(swTarget, plan, Resolution::CloudActive);                       // take the PC's, converted
    CHECK(out.ok && out.changed_local);
    CHECK_EQ(unpack(read(swDisk, "/save", "Farm_1/Farm_1")), std::string("<SaveGame>pc day 10</SaveGame>"));

    // the Switch's saves are gone while the cloud has them: a conflict. "Keep this device" never empties the cloud; only the player's "Delete the cloud saves" does
    swDisk.data.erase("/save/Farm_1/Farm_1");
    swDisk.data.erase("/save/Farm_1/SaveGameInfo");
    CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Conflict && plan.local.files.empty() && plan.latest.count == 2);
    out = sw.execute(swTarget, plan, Resolution::LocalActive);
    CHECK(!out.ok && !out.changed_cloud);
    out = sw.execute(swTarget, plan, Resolution::DeleteCloud);
    CHECK(out.ok && out.changed_cloud && !out.changed_local);
    CHECK(cloudDisk.data.count("/cloud/games/" + binding.key + "/current/saves/Farm_1/Farm_1") == 0);
    CHECK(plan_of(sw, swTarget, plan) && plan.action != Action::Conflict && plan.action != Action::Upload && plan.action != Action::Download);
    // the cloud's saves were kept as a backup, and the other device deletes its own at its next sync (keeping a copy, as for any download)
    bool backedUp = false;
    for (const auto &[path, data] : cloudDisk.data) { (void)data; backedUp = backedUp || (path.find("/cloud/games/" + binding.key + "/backups/") == 0); }
    CHECK(backedUp);
    CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Download);
    CHECK(pc.execute(pcTarget, plan).ok);
    CHECK(pcDisk.data.count("/pc/Farm_1/Farm_1") == 0);

    // "Cancel": nothing is marked as synced, the cloud's manifest is as it was and a download leaves the device alone; the next sync does it
    {
        swDisk.put("/save", "Farm_1/Farm_1", pack("<SaveGame>day 11</SaveGame>"));
        auto stop = std::make_shared<std::atomic<bool>>(false);
        sw.set_cancel(stop);
        CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Upload);
        const std::string before = cloudDisk.data["/cloud/games/" + binding.key + "/manifest.json"];
        stop->store(true);
        out = sw.execute(swTarget, plan);
        CHECK(!out.ok && out.cancelled && !out.changed_cloud);
        CHECK_EQ(cloudDisk.data["/cloud/games/" + binding.key + "/manifest.json"], before);
        stop->store(false);
        CHECK(plan_of(sw, swTarget, plan) && plan.action == Action::Upload && sw.execute(swTarget, plan).ok);
        pc.set_cancel(stop);
        CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Download);
        const std::string mine = read(pcDisk, "/pc", "Farm_1/Farm_1");
        stop->store(true);
        out = pc.execute(pcTarget, plan);
        CHECK(!out.ok && out.cancelled && !out.changed_local);
        CHECK_EQ(read(pcDisk, "/pc", "Farm_1/Farm_1"), mine);
        stop->store(false);
        CHECK(plan_of(pc, pcTarget, plan) && plan.action == Action::Download && pc.execute(pcTarget, plan).ok);
        CHECK(read(pcDisk, "/pc", "Farm_1/Farm_1").find("day 11") != std::string::npos);
    }

    // a plan that was not made for a Carryover game is refused, not guessed at
    Plan foreign;
    CHECK(!sw.execute(swTarget, foreign).ok);
}
