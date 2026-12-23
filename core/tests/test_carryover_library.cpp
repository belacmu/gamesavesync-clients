// Carryover's library.json: reading it, and registering a console game in it as a guest without disturbing what other devices wrote.
#include "gss/carryover.hpp"
#include "gss/carryover_library.hpp"
#include "gss/json.hpp"
#include "gss/recipe.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"

using namespace gss;
using namespace gss::carryover;

namespace
{
    const char *STEAM_ID = "11111111-2222-4333-8444-555555555555";
    const char *EDEN_ID  = "99999999-8888-4777-8666-555555555555";
    const char *KART_ID  = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

    // A library as Carryover writes it: Stardew from Steam with a native slot on a PC and a Steam Deck, Eden as an emulator, and a Switch game that
    // Eden plays. The fields our code does not know ("futureField", "art") must survive.
    std::string their_library()
    {
        return R"({
  "version": 2,
  "games": [
    {
      "id": "11111111-2222-4333-8444-555555555555",
      "name": "Stardew Valley",
      "storeAppId": "413150",
      "art": {"hero": "hero.png"},
      "slots": [{"key": "saves", "label": "Saves", "exclude": ["*_old"]}],
      "devices": {
        "pc-1": {"deviceName": "Desktop", "paths": {"saves": "{appdata}/StardewValley/Saves"}, "launchMode": "direct", "updatedAt": "2026-11-12T10:00:00Z", "futureField": 7},
        "deck-1": {"deviceName": "Steam Deck", "paths": {"saves": "{proton:413150}/StardewValley/Saves"}, "launchMode": "steamwrap", "updatedAt": "2026-11-13T10:00:00Z"}
      },
      "createdAt": "2026-11-12T10:00:00Z",
      "updatedAt": "2026-11-12T10:00:00Z"
    },
    {
      "id": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
      "name": "Mario Kart 8",
      "emulators": [{"emulatorId": "99999999-8888-4777-8666-555555555555", "slots": [{"key": "saves", "label": "Saves"}]}],
      "devices": {"pc-1": {"deviceName": "Desktop", "launchMode": "direct", "emulators": {"99999999-8888-4777-8666-555555555555": {"paths": {"saves": "/eden/save"}}}, "updatedAt": "2026-11-14T10:00:00Z"}},
      "createdAt": "2026-11-14T10:00:00Z",
      "updatedAt": "2026-11-14T10:00:00Z"
    },
    {
      "id": "dddddddd-dddd-4ddd-8ddd-dddddddddddd",
      "name": "Old Game",
      "deleted": true,
      "deletedAt": "2026-11-15T10:00:00Z",
      "devices": {},
      "createdAt": "2026-10-12T10:00:00Z",
      "updatedAt": "2026-11-15T10:00:00Z"
    }
  ],
  "emulators": [{"id": "99999999-8888-4777-8666-555555555555", "name": "Eden", "preset": "eden", "devices": {"pc-1": {"exe": "/apps/eden", "updatedAt": "2026-11-14T10:00:00Z"}}, "createdAt": "2026-11-14T10:00:00Z", "updatedAt": "2026-11-14T10:00:00Z"}],
  "devices": {"pc-1": {"name": "Desktop", "platform": "linux", "updatedAt": "2026-11-12T10:00:00Z"}, "deck-1": {"name": "Steam Deck", "platform": "linux", "updatedAt": "2026-11-13T10:00:00Z"}}
})";
    }

    const DeviceRef SWITCH{"switch-1", "Calebs Switch", ""};
    const DeviceRef HANDHELD{"handheld-1", "RG34XX SP", "linux"};
    const std::string NOW = "2026-11-27T10:00:00.000Z";

    // A cloud where another device writes library.json right after we have read it (the moment that matters).
    class RacingCloud : public Cloud
    {
        public:
            explicit RacingCloud(Cloud &inner) : m_inner(inner) {}
            std::string interfere_with;     // what "another device" writes
            int interfere_on_read{0};       // which read of library.json (1 = the first) is followed by their write; 0 = never
            int reads{0};
            Result list(const std::string &dir, std::vector<CloudEntry> &out) override { return m_inner.list(dir, out); }
            Result read(const std::string &path, std::string &out) override
            {
                const Result result = m_inner.read(path, out);
                if (path == "library.json" && ++reads == interfere_on_read) { m_inner.write(path, interfere_with); }
                return result;
            }
            bool write(const std::string &path, const std::string &data) override { if (path == "library.json") { ++library_writes; } return m_inner.write(path, data); }
            bool remove(const std::string &path) override { return m_inner.remove(path); }
            int library_writes{0};

        private:
            Cloud &m_inner;
    };

    Json parse_json(const std::string &text) { Json json; Json::parse(text, json); return json; }
    const Json &game_json(const Json &doc, const std::string &id) { for (const Json &g : doc.get("games").items()) { if (g.get("id").str() == id) { return g; } } static Json none; return none; }
} // namespace

void test_carryover_library()
{
    // ---- reading ---------------------------------------------------------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse("", library, error) && library.games().empty());            // no library yet
        CHECK(!Library::parse("not json", library, error));
        CHECK(!Library::parse("[1,2]", library, error));
        // a newer catalog is read as far as it can be understood, and is marked so that nothing writes it back
        CHECK(Library::parse(R"({"version": 4, "games": [{"id": "g-new", "name": "From The Future", "futureField": {"x": 1}}]})", library, error));
        CHECK(library.read_only() && library.games().size() == size_t(1) && library.games()[0].name == "From The Future");
        CHECK(!Library::parse(R"({"version": 4, "games": {}})", library, error));   // still has to be a catalog
        CHECK(Library::parse(R"({"version": 3, "games": []})", library, error) && !library.read_only());
        CHECK(Library::parse("", library, error) && !library.read_only());
        CHECK(!Library::parse(R"({"version": 2, "games": [{"name": "no id"}]})", library, error));
        CHECK(!Library::parse(R"({"version": 2, "games": {}})", library, error));
        CHECK(Library::parse(their_library(), library, error));
        CHECK_EQ(library.games().size(), size_t(2));                                        // the trash is not listed
        GameInfo stardew;
        CHECK(library.find_game("413150", "whatever", stardew) && stardew.id == STEAM_ID);  // by store id first
        CHECK(library.find_game("", "  stardew VALLEY ", stardew) && stardew.id == STEAM_ID);   // then by name, ignoring case and spacing
        CHECK(library.find_game("999", "Mario Kart 8", stardew) && stardew.name == "Mario Kart 8");
        CHECK(!library.find_game("", "Old Game", stardew));                                // in the trash: not found
        CHECK(!library.find_game("", "Nothing", stardew));
        CHECK(library.game(STEAM_ID, stardew));
        CHECK(stardew.slots.size() == 1 && stardew.slots[0].key == "saves" && stardew.slots[0].exclude == std::vector<std::string>{"*_old"});
        CHECK_EQ(library.device_paths(STEAM_ID, "deck-1", "").at("saves"), std::string("{proton:413150}/StardewValley/Saves"));
        CHECK_EQ(library.device_paths("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee", "pc-1", EDEN_ID).at("saves"), std::string("/eden/save"));
        CHECK(library.device_paths(STEAM_ID, "nobody", "").empty());
        CHECK_EQ(library.cloud_key(STEAM_ID, ""), std::string(STEAM_ID));
        CHECK_EQ(library.cloud_key(STEAM_ID, "profile"), std::string(STEAM_ID) + ".profile");
        // unknown fields and other devices' entries survive a round trip
        const Json again = parse_json(library.dump());
        CHECK_EQ(again.get("games").items()[0].get("art").get("hero").str(), std::string("hero.png"));
        CHECK_EQ(again.get("games").items()[0].get("devices").get("pc-1").get("futureField").num(), 7.0);
        CHECK_EQ(again.get("emulators").items()[0].get("preset").str(), std::string("eden"));
    }

    // ---- registering a Switch as a device of the game the PC already has ---------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        const Json before = parse_json(library.dump());
        Registration reg;
        CHECK(register_native_game(library, SWITCH, "Stardew Valley", "413150", "nxsave:0100E65002BB8000", "", NOW, reg, error));
        CHECK(!reg.created && reg.game_id == STEAM_ID);
        CHECK_EQ(reg.cloud_key, std::string(STEAM_ID));                                  // the game's own cloud folder, the one the PC uses
        CHECK_EQ(reg.slot.key, std::string("saves"));
        CHECK(reg.slot.exclude == std::vector<std::string>{"*_old"});                    // and the filters every device uses for it
        const Json after = parse_json(library.dump());
        const Json &game = game_json(after, STEAM_ID);
        // nothing shared changed, so the game's own updatedAt stays (a rename made on the PC must not lose to our older copy)
        CHECK_EQ(game.get("updatedAt").str(), std::string("2026-11-12T10:00:00Z"));
        CHECK_EQ(game.get("slots").dump(), game_json(before, STEAM_ID).get("slots").dump());
        CHECK(!game.has("emulators"));                                                   // no profile, no emulator: the same save
        const Json &mine = game.get("devices").get("switch-1");
        CHECK_EQ(mine.get("deviceName").str(), std::string("Calebs Switch"));
        CHECK_EQ(mine.get("launchMode").str(), std::string("direct"));
        CHECK_EQ(mine.get("updatedAt").str(), NOW);
        CHECK_EQ(mine.get("paths").get("saves").str(), std::string("nxsave:0100E65002BB8000"));
        CHECK_EQ(library.device_paths(STEAM_ID, "switch-1", "").at("saves"), std::string("nxsave:0100E65002BB8000"));
        // other devices, other games, emulators and unknown fields are exactly as they were
        CHECK_EQ(game.get("devices").get("pc-1").dump(), game_json(before, STEAM_ID).get("devices").get("pc-1").dump());
        CHECK_EQ(game.get("devices").get("deck-1").dump(), game_json(before, STEAM_ID).get("devices").get("deck-1").dump());
        CHECK_EQ(game.get("art").dump(), game_json(before, STEAM_ID).get("art").dump());
        CHECK_EQ(game_json(after, "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee").dump(), game_json(before, "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee").dump());
        CHECK_EQ(game_json(after, "dddddddd-dddd-4ddd-8ddd-dddddddddddd").dump(), game_json(before, "dddddddd-dddd-4ddd-8ddd-dddddddddddd").dump());
        CHECK_EQ(after.get("emulators").dump(), before.get("emulators").dump());
        // the device record has no platform: it is not an OS Carryover knows
        CHECK_EQ(after.get("devices").get("switch-1").get("name").str(), std::string("Calebs Switch"));
        CHECK(!after.get("devices").get("switch-1").has("platform"));
        CHECK_EQ(after.get("devices").get("pc-1").dump(), before.get("devices").get("pc-1").dump());

        // doing it again changes nothing at all
        const std::string once = library.dump();
        Registration reg2;
        CHECK(register_native_game(library, SWITCH, "Stardew Valley", "413150", "nxsave:0100E65002BB8000", "", "2026-11-28T10:00:00.000Z", reg2, error));
        CHECK_EQ(library.dump(), once);
        CHECK_EQ(reg2.cloud_key, reg.cloud_key);

        // a second device of ours: one more device entry, same cloud folder, nothing shared touched
        Registration reg3;
        CHECK(register_native_game(library, HANDHELD, "Stardew Valley", "413150", "/mnt/SDCARD/Saves/stardew", "saves", "2026-11-29T10:00:00.000Z", reg3, error));
        const Json third = parse_json(library.dump());
        CHECK_EQ(game_json(third, STEAM_ID).get("updatedAt").str(), std::string("2026-11-12T10:00:00Z"));
        CHECK_EQ(reg3.cloud_key, reg.cloud_key);
        CHECK_EQ(game_json(third, STEAM_ID).get("devices").get("handheld-1").get("paths").get("saves").str(), std::string("/mnt/SDCARD/Saves/stardew"));
        CHECK_EQ(third.get("devices").get("handheld-1").get("platform").str(), std::string("linux"));
        // the path changing is this device's change only
        Registration reg4;
        CHECK(register_native_game(library, SWITCH, "Stardew Valley", "413150", "nxsave:0100E65002BB8001", "", "2026-11-30T10:00:00.000Z", reg4, error));
        const Json fourth = parse_json(library.dump());
        CHECK_EQ(game_json(fourth, STEAM_ID).get("updatedAt").str(), std::string("2026-11-12T10:00:00Z"));
        CHECK_EQ(game_json(fourth, STEAM_ID).get("devices").get("switch-1").get("updatedAt").str(), std::string("2026-11-30T10:00:00.000Z"));
        CHECK_EQ(game_json(fourth, STEAM_ID).get("devices").get("handheld-1").dump(), game_json(third, STEAM_ID).get("devices").get("handheld-1").dump());
        CHECK_EQ(fourth.get("version").num(), 2.0);
        // a slot that the game does not have is refused as "name the one" when it is not given, and added when it is
        Registration reg5;
        CHECK(register_native_game(library, SWITCH, "Stardew Valley", "413150", "nxsave:0100E65002BB8001", "config", NOW, reg5, error));
        const Json fifth = parse_json(library.dump());
        CHECK_EQ(game_json(fifth, STEAM_ID).get("slots").items().size(), size_t(2));
        CHECK_EQ(game_json(fifth, STEAM_ID).get("updatedAt").str(), NOW);                 // a shared setting changed: it must win the merge
        // two slots now and none named: the first this device has a folder for is the one it syncs, and the other comes with its folder
        Registration reg6;
        CHECK(register_native_game(library, SWITCH, "Stardew Valley", "413150", "nxsave:X", "", NOW, reg6, error));
        CHECK_EQ(reg6.slot.key, std::string("saves"));
        CHECK_EQ(reg6.others.size(), size_t(1));
        CHECK_EQ(reg6.other_paths.at("config"), std::string("nxsave:0100E65002BB8001"));
    }

    // ---- the emulation group: the default for a game nothing says is PC-compatible ----------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        const Json before = parse_json(library.dump());
        GameSpec spec;
        spec.name = "Mario Kart 8"; spec.save_path = "nxsave:0100152000022000";
        spec.emulator = EmulatorSpec{"Nintendo Switch (console)", "", {"switch"}};
        CHECK(spec.group == Group::Emulation);                                          // the default
        Registration reg;
        CHECK(register_game(library, SWITCH, spec, false, NOW, reg, error));
        const std::string mk = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
        CHECK(reg.group == Group::Emulation && !reg.created && reg.game_id == mk);
        CHECK_EQ(reg.emulator_id, emulator_id_for("Nintendo Switch (console)"));
        CHECK_EQ(emulator_id_for("nintendo switch (console)"), emulator_id_for("Nintendo  Switch (Console)"));   // every device derives the same id
        CHECK_EQ(reg.cloud_key, mk + "." + reg.emulator_id);                            // its own folder, not Eden's and not the game's
        CHECK_EQ(reg.slot.key, std::string("saves"));
        const Json after = parse_json(library.dump());
        const Json &game = game_json(after, mk);
        CHECK_EQ(game.get("emulators").items().size(), size_t(2));                      // Eden's profile and ours
        CHECK_EQ(game.get("emulators").items()[0].dump(), game_json(before, mk).get("emulators").items()[0].dump());
        CHECK_EQ(game.get("updatedAt").str(), NOW);                                     // a new profile is a shared change
        CHECK_EQ(game.get("devices").get("pc-1").dump(), game_json(before, mk).get("devices").get("pc-1").dump());
        CHECK_EQ(game.get("devices").get("switch-1").get("emulators").get(reg.emulator_id).get("paths").get("saves").str(), std::string("nxsave:0100152000022000"));
        CHECK(game.get("devices").get("switch-1").get("paths").members().empty());      // nothing in the PC group
        const Json &emulators = after.get("emulators");
        CHECK_EQ(emulators.items().size(), size_t(2));
        CHECK_EQ(emulators.items()[0].dump(), before.get("emulators").items()[0].dump());   // Eden's record is untouched
        CHECK_EQ(emulators.items()[1].get("name").str(), std::string("Nintendo Switch (console)"));
        CHECK_EQ(emulators.items()[1].get("platforms").items()[0].str(), std::string("switch"));   // PCs and Android are not asked to set it up
        // again: nothing changes; a second console of ours lands in the same folder
        const std::string once = library.dump();
        Registration again;
        CHECK(register_game(library, SWITCH, spec, false, "2026-12-01T00:00:00.000Z", again, error));
        CHECK_EQ(library.dump(), once);
        Registration second;
        CHECK(register_game(library, HANDHELD, spec, false, "2026-12-02T00:00:00.000Z", second, error));
        CHECK_EQ(second.cloud_key, reg.cloud_key);
        CHECK_EQ(game_json(parse_json(library.dump()), mk).get("updatedAt").str(), NOW);   // only a device entry was added
    }

    // ---- the override: a Switch save that joins the Eden profile somebody already has -----------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        const Json before = parse_json(library.dump());
        GameSpec spec;
        spec.name = "Mario Kart 8"; spec.save_path = "nxsave:0100152000022000";
        spec.emulator = EmulatorSpec{"Eden", "eden", {}};
        Registration reg;
        CHECK(register_game(library, SWITCH, spec, false, NOW, reg, error));
        const std::string mk = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
        CHECK_EQ(reg.emulator_id, std::string(EDEN_ID));                                // their emulator, found by preset
        CHECK_EQ(reg.cloud_key, mk + "." + EDEN_ID);                                    // the folder Eden on the PC already syncs
        CHECK_EQ(reg.slot.key, std::string("saves"));                                   // the profile's own slot
        const Json after = parse_json(library.dump());
        CHECK_EQ(after.get("emulators").dump(), before.get("emulators").dump());        // we do not claim to have Eden installed
        CHECK_EQ(game_json(after, mk).get("updatedAt").str(), std::string("2026-11-14T10:00:00Z"));   // nothing shared changed
        CHECK_EQ(game_json(after, mk).get("emulators").dump(), game_json(before, mk).get("emulators").dump());
        CHECK_EQ(game_json(after, mk).get("devices").get("switch-1").get("emulators").get(EDEN_ID).get("paths").get("saves").str(), std::string("nxsave:0100152000022000"));
        // by name works too, ignoring case
        Library other;
        CHECK(Library::parse(their_library(), other, error));
        spec.emulator = EmulatorSpec{"eden", "", {}};
        Registration byName;
        CHECK(register_game(other, SWITCH, spec, false, NOW, byName, error));
        CHECK_EQ(byName.emulator_id, std::string(EDEN_ID));
    }

    // ---- moving a game between the groups: only this device's entry moves, the cloud folders stay ----------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        GameSpec pc;
        pc.name = "Stardew Valley"; pc.store_app_id = "413150"; pc.save_path = "nxsave:0100E65002BB8000"; pc.group = Group::PcCompatible;
        pc.emulator = EmulatorSpec{"Nintendo Switch (console)", "", {"switch"}};
        Registration inPc;
        CHECK(register_game(library, SWITCH, pc, false, NOW, inPc, error));
        CHECK_EQ(inPc.cloud_key, std::string(STEAM_ID));
        GameSpec emu = pc;
        emu.group = Group::Emulation;
        Registration inEmu;
        CHECK(register_game(library, SWITCH, emu, true, "2026-12-01T00:00:00.000Z", inEmu, error));      // moved to the emulation group
        CHECK_EQ(inEmu.cloud_key, std::string(STEAM_ID) + "." + inEmu.emulator_id);
        Json doc = parse_json(library.dump());
        CHECK(game_json(doc, STEAM_ID).get("devices").get("switch-1").get("paths").members().empty());   // out of the PC group
        CHECK_EQ(library.device_paths(STEAM_ID, "switch-1", inEmu.emulator_id).at("saves"), std::string("nxsave:0100E65002BB8000"));
        CHECK_EQ(game_json(doc, STEAM_ID).get("devices").get("pc-1").dump(), game_json(parse_json(their_library()), STEAM_ID).get("devices").get("pc-1").dump());
        Registration back;
        CHECK(register_game(library, SWITCH, pc, true, "2026-12-02T00:00:00.000Z", back, error));        // and back again
        CHECK_EQ(back.cloud_key, std::string(STEAM_ID));
        doc = parse_json(library.dump());
        CHECK(library.device_paths(STEAM_ID, "switch-1", inEmu.emulator_id).empty());
        CHECK_EQ(library.device_paths(STEAM_ID, "switch-1", "").at("saves"), std::string("nxsave:0100E65002BB8000"));
        // without "move" the old entry is left (a device can be in both: it is two separate cloud folders)
        Registration both;
        CHECK(register_game(library, SWITCH, emu, false, "2026-12-03T00:00:00.000Z", both, error));
        CHECK(!library.device_paths(STEAM_ID, "switch-1", "").empty() && !library.device_paths(STEAM_ID, "switch-1", both.emulator_id).empty());
    }

    // ---- refusals for the emulation group ------------------------------------------------------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        const std::string before = library.dump();
        GameSpec spec;
        spec.name = "Mario Kart 8"; spec.save_path = "/x";
        Registration reg;
        CHECK(!register_game(library, SWITCH, spec, false, NOW, reg, error) && !error.empty());           // no emulator named
        error.clear();
        CHECK_EQ(library.dump(), before);
        spec.emulator = EmulatorSpec{"Nintendo Switch (console)", "", {"switch"}};
        spec.slot_key = "a/b";
        CHECK(!register_game(library, SWITCH, spec, false, NOW, reg, error) && !error.empty());
        error.clear();
        // a profile with two slots and none named: the first; one named is used
        Library two;
        CHECK(Library::parse(R"({"version":2,"games":[{"id":"g1","name":"Two Slots","slots":[],"emulators":[{"emulatorId":"e1","slots":[{"key":"a","label":"A"},{"key":"b","label":"B"}]}],"devices":{}}],
                              "emulators":[{"id":"e1","name":"Eden","devices":{}}]})", two, error));
        GameSpec s2;
        s2.name = "Two Slots"; s2.save_path = "/x"; s2.emulator = EmulatorSpec{"Eden", "", {}};
        CHECK(register_game(two, SWITCH, s2, false, NOW, reg, error) && reg.slot.key == "a" && reg.others.size() == 1 && reg.others[0].key == "b");
        s2.slot_key = "b";
        CHECK(register_game(two, SWITCH, s2, false, NOW, reg, error) && reg.slot.key == "b");
    }

    // ---- the group rule, and binding a recipe's game over a cloud ------------------------------------------------------------------
    {
        Recipe recipe;
        std::string error;
        CHECK(parse_recipe(R"({"schema":1,"id":"stardew","name":"Stardew Valley","links":{"steam":413150},"locations":[
            {"id":"sw","platform":"switch","group":"pc","paths":["nxsave:0100E65002BB8000"]},{"id":"sw2","platform":"switch","paths":["nxsave:0100AAAA00000000"]},
            {"id":"port","platform":"switch","paths":["sdmc:/switch/port/saves"]},
            {"id":"rom","platform":"baseos","emulator":"RetroArch mGBA","paths":["/mnt/SDCARD/Saves/GBA"]},
            {"id":"mac","platform":"mac","paths":["/y"]},{"id":"win","platform":"windows","paths":["/y"]},{"id":"lin","platform":"linux","paths":["/y"]},
            {"id":"hand","platform":"baseos","paths":["/z"]},{"id":"emu","platform":"mac","group":"emulation","paths":["/z"]}]})", recipe, error));
        CHECK_EQ(recipe.store_app_id, std::string("413150"));
        CHECK(group_for(*recipe.find_location("sw")) == Group::PcCompatible);        // the recipe says so
        CHECK(group_for(*recipe.find_location("sw2")) == Group::Emulation);          // a retail game's save data that nothing marks as the PC's: a console save
        CHECK(group_for(*recipe.find_location("port")) == Group::PcCompatible);      // a homebrew port on the Switch: a plain folder of the game itself
        CHECK(group_for(*recipe.find_location("rom")) == Group::Emulation);          // a ROM's save names its emulator, wherever it is
        CHECK(group_for(*recipe.find_location("mac")) == Group::PcCompatible);       // a PC is one by nature
        CHECK(group_for(*recipe.find_location("win")) == Group::PcCompatible && group_for(*recipe.find_location("lin")) == Group::PcCompatible);
        CHECK(group_for(*recipe.find_location("hand")) == Group::PcCompatible);      // a port on a handheld (PortMaster): the same game as the PC one
        CHECK(group_for(*recipe.find_location("emu")) == Group::Emulation);          // and the recipe can override a PC
        CHECK_EQ(default_emulator_name(*recipe.find_location("sw")), std::string("Nintendo Switch (console)"));
        CHECK_EQ(default_emulator_name(*recipe.find_location("mac")), std::string(""));
        // a recipe can name the emulator (a ROM game on a handheld or on a Switch): that name wins, and it makes any platform able to be in the emulation group
        Recipe rom;
        CHECK(parse_recipe(R"({"schema":1,"id":"gba","name":"A GBA Game","locations":[
            {"id":"hand","platform":"baseos","group":"emulation","emulator":"RetroArch mGBA","paths":["/mnt/SDCARD/Saves/GBA"]},
            {"id":"sw","platform":"switch","group":"emulation","emulator":"RetroArch mGBA","paths":["sdmc:/retroarch/saves"]}]})", rom, error));
        CHECK_EQ(default_emulator_name(*rom.find_location("hand")), std::string("RetroArch mGBA"));
        CHECK_EQ(default_emulator_name(*rom.find_location("sw")), std::string("RetroArch mGBA"));
        CHECK_EQ(emulator_id_for("RetroArch mGBA"), emulator_id_for("retroarch  mGBA"));
        {   // both devices land in the same game, the same emulator profile and the same cloud folder
            MemoryFiles disk2;
            FolderCloud cloud2(disk2, "/cloud");
            BindRequest a;
            a.device = DeviceRef{"hand-1", "RG34XX", "linux"}; a.now = NOW;
            a.game.name = "A GBA Game"; a.game.save_path = "/mnt/SDCARD/Saves/GBA"; a.game.group = group_for(*rom.find_location("hand"));
            a.game.emulator = EmulatorSpec{default_emulator_name(*rom.find_location("hand")), "", {}};
            BindRequest b = a;
            b.device = DeviceRef{"sw-1", "Switch", ""}; b.game.save_path = "sdmc:/retroarch/saves"; b.game.emulator = EmulatorSpec{default_emulator_name(*rom.find_location("sw")), "", {}};
            Registration ra, rb;
            CHECK(bind_game(cloud2, a, ra, error) && ra.group == Group::Emulation && ra.created);
            CHECK(bind_game(cloud2, b, rb, error) && !rb.created);
            CHECK_EQ(ra.cloud_key, rb.cloud_key);
            CHECK(ra.cloud_key.find('.') != std::string::npos);
        }
        Recipe noLinks;
        CHECK(parse_recipe(R"({"schema":1,"id":"g","name":"G","locations":[{"id":"a","platform":"mac","paths":["/y"]}]})", noLinks, error) && noLinks.store_app_id.empty());

        MemoryFiles disk;
        FolderCloud cloud(disk, "/cloud");
        BindRequest request;
        request.device = SWITCH;
        request.now = NOW;
        request.game.name = "Stardew Valley"; request.game.store_app_id = recipe.store_app_id; request.game.save_path = "nxsave:0100E65002BB8000";
        request.game.group = group_for(*recipe.find_location("sw"));
        Registration reg;
        CHECK(bind_game(cloud, request, reg, error));
        CHECK(reg.created && reg.group == Group::PcCompatible && reg.cloud_key == reg.game_id && reg.slot.key == "saves");
        Registration again;
        CHECK(bind_game(cloud, request, again, error) && !again.created && again.game_id == reg.game_id);
        // a second device, with the PC already in the library, lands in the same game by its store id
        BindRequest other = request;
        other.device = HANDHELD; other.game.name = "Stardew"; other.game.save_path = "/mnt/SDCARD/Saves/stardew";
        Registration third;
        CHECK(bind_game(cloud, other, third, error) && third.game_id == reg.game_id);
    }

    // ---- recipes say which group a location is in ----------------------------------------------------------------------------------------
    {
        Recipe recipe;
        std::string error;
        CHECK(parse_recipe(R"({"schema":1,"id":"g","name":"G","locations":[{"id":"a","platform":"switch","group":"pc","paths":["/x"]},{"id":"b","platform":"mac","paths":["/y"]},{"id":"c","platform":"switch","group":"emulation","paths":["/z"]}]})", recipe, error));
        CHECK_EQ(recipe.find_location("a")->group, std::string("pc"));
        CHECK_EQ(recipe.find_location("b")->group, std::string(""));                       // not said: treated as emulation by whoever registers it
        CHECK_EQ(recipe.find_location("c")->group, std::string("emulation"));
        CHECK(!parse_recipe(R"({"schema":1,"id":"g","name":"G","locations":[{"id":"a","platform":"switch","group":"maybe","paths":["/x"]}]})", recipe, error));
    }

    // ---- a game that has no native slot (it is only played in an emulator so far) ----------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        Registration reg;
        CHECK(register_native_game(library, SWITCH, "Mario Kart 8", "", "/save", "", NOW, reg, error));
        CHECK(!reg.created && reg.slot.key == "saves");
        const Json doc = parse_json(library.dump());
        const Json &game = game_json(doc, "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
        CHECK_EQ(game.get("slots").items().size(), size_t(1));
        CHECK_EQ(game.get("updatedAt").str(), NOW);
        CHECK_EQ(game.get("emulators").items().size(), size_t(1));                                       // Eden's profile is as it was
        CHECK_EQ(game.get("devices").get("pc-1").dump(), game_json(parse_json(their_library()), "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee").get("devices").get("pc-1").dump());
    }

    // ---- a slot this registration creates gets the recipe's filters, and the next device inherits them ---------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(R"({"version":2,"games":[]})", library, error));
        GameSpec spec;
        spec.name = "Insaniquarium"; spec.save_path = "/a"; spec.group = Group::PcCompatible;
        spec.slot_include = {"*.dat"}; spec.slot_exclude = {"*_old"};
        Registration first;
        CHECK(register_game(library, SWITCH, spec, false, NOW, first, error));
        CHECK(first.created && first.slot.include == std::vector<std::string>{"*.dat"} && first.slot.exclude == std::vector<std::string>{"*_old"});
        GameSpec other;
        other.name = "Insaniquarium"; other.save_path = "/b"; other.group = Group::PcCompatible;      // a device whose recipe says nothing about filters
        Registration second;
        CHECK(register_game(library, HANDHELD, other, false, NOW, second, error));
        CHECK(!second.created && second.slot.include == std::vector<std::string>{"*.dat"} && second.slot.exclude == std::vector<std::string>{"*_old"});
        // the same for an emulation save
        GameSpec rom;
        rom.name = "A ROM Game"; rom.save_path = "/r"; rom.emulator = EmulatorSpec{"RetroArch mGBA", "", {}}; rom.slot_include = {"*.srm"};
        Registration emu;
        CHECK(register_game(library, SWITCH, rom, false, NOW, emu, error) && emu.slot.include == std::vector<std::string>{"*.srm"});
    }

    // ---- a game the library does not have yet ----------------------------------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        Registration reg;
        CHECK(register_native_game(library, SWITCH, "Insaniquarium Deluxe", "", "/switch/insaniquarium/userdata", "", NOW, reg, error));
        CHECK(reg.created && reg.game_id.size() == 36 && reg.cloud_key == reg.game_id);
        const Json doc = parse_json(library.dump());
        CHECK_EQ(doc.get("games").items().size(), size_t(4));
        const Json &fresh = game_json(doc, reg.game_id);
        CHECK_EQ(fresh.get("name").str(), std::string("Insaniquarium Deluxe"));
        CHECK(!fresh.has("storeAppId"));
        CHECK_EQ(fresh.get("createdAt").str(), NOW);
        CHECK_EQ(fresh.get("slots").items()[0].get("key").str(), std::string("saves"));
        // a game in the trash is not revived by accident: a new one is made
        Registration reg2;
        CHECK(register_native_game(library, SWITCH, "Old Game", "", "/x", "", NOW, reg2, error));
        CHECK(reg2.created && reg2.game_id != "dddddddd-dddd-4ddd-8ddd-dddddddddddd");
        // next time the game is found again
        Registration reg3;
        CHECK(register_native_game(library, SWITCH, "insaniquarium deluxe", "", "/switch/insaniquarium/userdata", "", NOW, reg3, error));
        CHECK(!reg3.created && reg3.game_id == reg.game_id);
    }

    // ---- refusals -------------------------------------------------------------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        const std::string before = library.dump();
        CHECK(!library.ensure_native_slot(STEAM_ID, SlotInfo{"a/b", "", {}, {}}, NOW, error) && !error.empty());           // a slot name becomes a folder name
        error.clear();
        CHECK(!library.ensure_native_slot("nope", SlotInfo{"s", "", {}, {}}, NOW, error) && !error.empty());
        error.clear();
        CHECK(!library.set_device_paths(STEAM_ID, DeviceRef{"", "x", ""}, "", {}, NOW, error) && !error.empty());
        error.clear();
        CHECK(!library.set_device_paths(STEAM_ID, SWITCH, "bad.id", {}, NOW, error) && !error.empty());
        CHECK_EQ(library.dump(), before);                                                                                    // refusals change nothing
        error.clear();
        Registration reg;
        CHECK(!register_native_game(library, SWITCH, "", "", "/x", "", NOW, reg, error) && !error.empty());
        error.clear();
        CHECK(!register_native_game(library, SWITCH, "Stardew Valley", "413150", "/x", "a/b", NOW, reg, error) && !error.empty());
    }

    // ---- devices: a forgotten device that comes back, and a platform change ---------------------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(R"({"version":3,"games":[],"devices":{"old-1":{"name":"Old","platform":"linux","updatedAt":"2026-11-01T00:00:00Z","forgottenAt":"2026-11-05T00:00:00Z"}}})", library, error));
        CHECK(library.register_device(DeviceRef{"old-1", "Old", "linux"}, NOW, error));       // forgotten, so registering again is a change
        const Json doc = parse_json(library.dump());
        CHECK_EQ(doc.get("devices").get("old-1").get("updatedAt").str(), NOW);
        CHECK_EQ(doc.get("devices").get("old-1").get("forgottenAt").str(), std::string("2026-11-05T00:00:00Z"));   // Carryover keeps this: the later of both
        CHECK_EQ(doc.get("version").num(), 3.0);
        CHECK(!library.register_device(DeviceRef{"old-1", "Old", "linux"}, "2026-12-01T00:00:00.000Z", error));   // no longer forgotten: nothing to do
        CHECK(library.register_device(DeviceRef{"old-1", "Renamed", "linux"}, "2026-12-02T00:00:00.000Z", error));
    }

    // ---- over a cloud, and when another device writes at the wrong moment ---------------------------------------------------
    {
        MemoryFiles disk;
        FolderCloud base(disk, "/cloud");
        RacingCloud cloud(base);
        std::string error;
        Registration reg;
        auto register_it = [&](Registration &into) { return update_library(cloud, [&](Library &l, std::string &e) { return register_native_game(l, SWITCH, "Stardew Valley", "413150", "nxsave:X", "", NOW, into, e); }, error); };
        CHECK(register_it(reg));                                // no library at all: ours is the first
        CHECK(reg.created);
        std::string text;
        CHECK(base.read("library.json", text) == Result::Ok);
        Library read;
        CHECK(read_library(cloud, read, error) && read.games().size() == 1);
        const int writes = cloud.library_writes;                // unchanged: no write
        Registration again;
        CHECK(register_it(again));
        CHECK_EQ(cloud.library_writes, writes);
        CHECK(!again.created && again.cloud_key == reg.cloud_key);
        // another device writes its own change right after our read: ours is made again on top of it, theirs is kept
        base.write("library.json", their_library());
        std::string theirs = their_library();
        const std::string needle = "\"name\": \"Mario Kart 8\"";
        theirs.replace(theirs.find(needle), needle.size(), "\"name\": \"Mario Kart 8 Deluxe\"");
        cloud.interfere_with = theirs;
        cloud.interfere_on_read = 1;       // right after our first read, before our check
        cloud.reads = 0;
        Registration raced;
        CHECK(register_it(raced));
        CHECK(base.read("library.json", text) == Result::Ok);
        const Json merged = parse_json(text);
        CHECK_EQ(game_json(merged, "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee").get("name").str(), std::string("Mario Kart 8 Deluxe"));   // theirs survived
        CHECK(game_json(merged, STEAM_ID).get("devices").get("switch-1").is_object());                                                  // and ours is in
        // a newer catalog can be read, but a change to it is refused and the file is left untouched
        base.write("library.json", R"({"version":9,"games":[]})");
        { Library peek; std::string peekError; CHECK(read_library(cloud, peek, peekError) && peek.read_only()); }   // reading it works
        CHECK(!register_it(raced));
        CHECK(error.find("newer") != std::string::npos);
        CHECK(base.read("library.json", text) == Result::Ok && text == R"({"version":9,"games":[]})");
    }

    // ---- a device that does not share its library: the list is its own, and comes back in one piece --------------------------
    {   // pictures: the library names them, the cloud's covers/ folder holds them
        const std::string T1 = "2026-01-01T00:00:00Z", T2 = "2026-01-02T00:00:00Z";
        Library library; std::string error; GameInfo info;
        const std::string id = library.add_game("One", "", "a", T1, error), other = library.add_game("Two", "", "b", T1, error);
        CHECK(library.set_cover(id, id + ".png", T2, error) && library.game(id, info) && info.cover == id + ".png");
        CHECK(library.dump().find("\"updatedAt\": \"" + T2) != std::string::npos || library.dump().find("\"updatedAt\":\"" + T2) != std::string::npos);   // so it wins the merge
        CHECK(!library.set_cover(id, id + ".png", T2, error) && error.empty());
        for (const char *bad : {"../x.png", "a/b.png", "a\\b.png", "..", "C:x"}) { error.clear(); CHECK(!library.set_cover(other, bad, T2, error) && !error.empty()); }
        error.clear();
        CHECK(library.set_cover(other, "two.jpg", T1, error) && library.delete_game(other, T2, error));
        CHECK(library.images(false) == std::vector<std::string>{id + ".png"} && library.images(true).size() == 2);
        Library hostile;
        CHECK(Library::parse(R"({"version":2,"games":[{"id":"x","cover":"../../etc/passwd","art":{"hero":"x_hero.png","logo":"a/b.png"}}]})", hostile, error));
        CHECK(hostile.images(true) == std::vector<std::string>{"x_hero.png"});
        std::vector<std::string> up, down;
        cover_delta({"both", "here", "newer-here", "newer-there", "nowhere", "same-age", "there"},
                    {{"both", {5, 1}}, {"here", {5, 1}}, {"newer-here", {5, 9}}, {"newer-there", {5, 1}}, {"same-age", {5, 3}}, {"unnamed", {1, 1}}},
                    {{"both", {5, 9}}, {"there", {5, 1}}, {"newer-here", {6, 1}}, {"newer-there", {6, 9}}, {"same-age", {6, 3}}}, up, down);
        CHECK((up == std::vector<std::string>{"here", "newer-here"}));
        CHECK((down == std::vector<std::string>{"newer-there", "same-age", "there"}));
        MemoryFiles disk; FolderCloud cloud(disk, "/cloud"); std::vector<CloudEntry> listed;
        cloud.write("covers/one.png", "12345");
        CHECK(cloud.list("covers", listed) == Result::Ok && listed.size() == 1 && listed[0].size == 5 && listed[0].mtime > 0);
    }

    {
        MemoryFiles disk; std::string error, own;
        FolderCloud cloud(disk, "/cloud");
        const std::string T1 = "2026-01-01T00:00:00Z", T2 = "2026-01-02T00:00:00Z", T3 = "2026-01-03T00:00:00Z";
        const DeviceRef me{"me", "Me", "linux"}, pc{"pc", "PC", "windows"};
        std::string shared1, shared2, mine;
        CHECK(update_library(cloud, [&](Library &l, std::string &e)
            { shared1 = l.add_game("One", "", "a", T1, e); shared2 = l.add_game("Two", "", "b", T1, e); return l.set_device_paths(shared1, me, "", {{"saves", "/one"}}, T1, e); }, error));
        std::string before; disk.read("/cloud", "library.json", before);
        cloud.own_library = std::make_shared<Cloud::OwnLibrary>();
        cloud.own_library->read  = [&](std::string &out) { if (own.empty()) { return Result::NotFound; } out = own; return Result::Ok; };
        cloud.own_library->write = [&](const std::string &text) { own = text; return true; };
        CHECK(update_library(cloud, [&](Library &l, std::string &e) { mine = l.add_game("Mine", "", "c", T2, e); return l.rename_game(shared1, "One, renamed here", T2, e) && l.link_store(shared1, "413150", T2, e); }, error));
        std::string after; disk.read("/cloud", "library.json", after);
        CHECK(after == before && own.find("One, renamed here") != std::string::npos);                    // the shared one is not touched
        Library list; GameInfo game;
        CHECK(read_library(cloud, list, error) && list.game(mine, game) && list.game(shared2, game));      // it started as the shared one was
        cloud.own_library.reset();
        // meanwhile the PC changed its own things
        CHECK(update_library(cloud, [&](Library &l, std::string &e) { return l.rename_game(shared2, "Two, renamed there", T3, e) && l.set_device_paths(shared1, pc, "", {{"saves", "C:/one"}}, T3, e); }, error));
        Library mineNow; CHECK(Library::parse(own, mineNow, error));
        CHECK(update_library(cloud, [&](Library &l, std::string &e) { return l.merge(mineNow, e); }, error));
        CHECK(read_library(cloud, list, error));
        CHECK(list.game(shared2, game) && game.name == "Two, renamed there");
        CHECK(list.game(mine, game) && game.name == "Mine");
        CHECK(list.device_paths(shared1, "pc", "").count("saves") == 1 && list.device_paths(shared1, "me", "").count("saves") == 1);
        const std::string once = list.dump();
        CHECK(list.merge(mineNow, error) && list.dump() == once);                                        // a second time changes nothing
    }

    // ---- joining a game the player picked from the library: by its id, not by store id or name ---------------------------------------
    {
        Library library;
        std::string error;
        CHECK(Library::parse(their_library(), library, error));
        // a game of the PC's with no store id (not from Steam) and its own name
        const std::string id = library.add_game("Insaniquarium (my copy)", "", "pc-1", NOW, error);
        CHECK(!id.empty());
        CHECK(library.ensure_native_slot(id, SlotInfo{"saves", "Saves", {"*.dat"}, {}}, NOW, error));
        CHECK(library.set_device_paths(id, DeviceRef{"pc-1", "Desktop", "linux"}, "", {{"saves", "/weird/folder/userdata"}}, NOW, error));

        // by name and store id it is not found (the recipe calls it something else and says it is Steam's)...
        GameInfo none;
        CHECK(!library.find_game("3320", "Insaniquarium Deluxe", none));
        {
            Library other = library;
            Registration by_guess;
            GameSpec spec;
            spec.name = "Insaniquarium Deluxe"; spec.store_app_id = "3320"; spec.save_path = "/mnt/SDCARD/ports/insaniquarium"; spec.group = Group::PcCompatible;
            CHECK(register_game(other, HANDHELD, spec, false, NOW, by_guess, error));
            CHECK(by_guess.created && by_guess.game_id != id);                        // ...so it would have been a second game
        }
        // ...but picked from the library by its id it joins the PC's game, whatever the recipe calls it
        Registration joined;
        GameSpec spec;
        spec.name = "Insaniquarium Deluxe"; spec.store_app_id = "3320"; spec.save_path = "/mnt/SDCARD/ports/insaniquarium"; spec.group = Group::PcCompatible; spec.game_id = id;
        CHECK(register_game(library, HANDHELD, spec, false, NOW, joined, error));
        CHECK(!joined.created && joined.game_id == id && joined.cloud_key == id);
        CHECK(joined.slot.key == "saves" && joined.slot.include == std::vector<std::string>{"*.dat"});     // the game's own filters, as the PC set them
        CHECK_EQ(library.device_paths(id, "handheld-1", "")["saves"], std::string("/mnt/SDCARD/ports/insaniquarium"));
        CHECK_EQ(library.device_paths(id, "pc-1", "")["saves"], std::string("/weird/folder/userdata"));       // the PC's is as it was
        GameInfo after;
        CHECK(library.game(id, after) && after.name == "Insaniquarium (my copy)" && after.store_app_id.empty());   // its name and (lack of) store id are not overwritten
        CHECK(library.games().size() == 3);                                                                    // the two of the fixture (the third is in the trash), and this one
        // who has it, and who has not
        CHECK((library.setup_devices(id, "") == std::vector<std::string>{"Desktop", "RG34XX SP"}) || (library.setup_devices(id, "") == std::vector<std::string>{"RG34XX SP", "Desktop"}));
        CHECK(library.set_up_on(id, "handheld-1") && library.set_up_on(id, "pc-1") && !library.set_up_on(id, "switch-1"));
        CHECK(library.set_up_on(KART_ID, "pc-1") && !library.set_up_on(KART_ID, "handheld-1"));                // an emulator profile counts as set up

        // an unknown or deleted game is refused, not silently created
        GameSpec ghost = spec;
        ghost.game_id = "00000000-0000-4000-8000-000000000000";
        CHECK(!register_game(library, HANDHELD, ghost, false, NOW, joined, error) && error.find("no longer in the shared library") != std::string::npos);
        GameSpec trashed = spec;
        trashed.game_id = "dddddddd-dddd-4ddd-8ddd-dddddddddddd";                                               // "Old Game", in the trash in the fixture
        CHECK(!register_game(library, HANDHELD, trashed, false, NOW, joined, error));

        // an emulator game: the PC's Mario Kart in Eden; the handheld picks it from the library and joins Eden's folder
        EmulatorInfo eden;
        CHECK(library.emulator_by_id(EDEN_ID, eden) && eden.name == "Eden" && eden.preset == "eden");
        CHECK(!library.emulator_by_id("nope", eden));
        GameSpec kart;
        kart.name = "Mario Kart 8 on the handheld"; kart.save_path = "/mnt/SDCARD/Saves/eden"; kart.group = Group::Emulation; kart.emulator = EmulatorSpec{"Eden", "", {}}; kart.game_id = KART_ID;
        Registration k;
        CHECK(register_game(library, HANDHELD, kart, false, NOW, k, error));
        CHECK(!k.created && k.game_id == KART_ID && k.emulator_id == EDEN_ID && k.cloud_key == std::string(KART_ID) + "." + EDEN_ID);
        CHECK((library.setup_devices(KART_ID, EDEN_ID) == std::vector<std::string>{"Desktop", "RG34XX SP"}) || (library.setup_devices(KART_ID, EDEN_ID) == std::vector<std::string>{"RG34XX SP", "Desktop"}));
    }
}

// The trash: a deletion is a tombstone that syncs to every device and keeps the game's settings for 30 days (Carryover's library.TrashRetention).
void test_carryover_trash()
{
    const std::string NOW = "2026-12-18T10:00:00.000Z";
    const std::string text = R"({
  "version": 2,
  "games": [
    {"id": "g-live", "name": "Stardew Valley", "storeAppId": "413150", "slots": [{"key": "saves", "label": "Saves"}],
     "devices": {"pc-1": {"deviceName": "Desktop", "paths": {"saves": "/home/me/saves"}, "launchMode": "direct", "updatedAt": "2026-11-12T10:00:00Z"}},
     "createdAt": "2026-11-12T10:00:00Z", "updatedAt": "2026-11-12T10:00:00Z"},
    {"id": "g-recent", "name": "Celeste", "slots": [{"key": "Saves", "label": "Saves"}], "deleted": true, "deletedAt": "2026-12-13T10:00:00Z",
     "devices": {"deck-1": {"deviceName": "Steam Deck", "paths": {"Saves": "/celeste"}, "launchMode": "direct", "updatedAt": "2026-11-13T10:00:00Z"}},
     "createdAt": "2026-11-13T10:00:00Z", "updatedAt": "2026-12-13T10:00:00Z"},
    {"id": "g-old", "name": "Hades", "slots": [{"key": "saves", "label": "Saves"}], "deleted": true, "deletedAt": "2026-10-28T10:00:00Z", "futureField": 1,
     "devices": {"pc-1": {"deviceName": "Desktop", "paths": {"saves": "/hades"}, "launchMode": "direct", "updatedAt": "2026-10-01T10:00:00Z"}},
     "createdAt": "2026-10-01T10:00:00Z", "updatedAt": "2026-10-28T10:00:00Z"},
    {"id": "g-legacy", "name": "No deletedAt", "slots": [{"key": "saves", "label": "Saves"}], "deleted": true,
     "devices": {"pc-1": {"deviceName": "Desktop", "paths": {"saves": "/x"}, "launchMode": "direct", "updatedAt": "2026-12-16T10:00:00Z"}},
     "createdAt": "2026-12-01T10:00:00Z", "updatedAt": "2026-12-16T10:00:00Z"},
    {"id": "g-gone", "name": "Long gone", "deleted": true, "deletedAt": "2026-09-01T10:00:00Z", "devices": {}, "createdAt": "2026-08-01T10:00:00Z", "updatedAt": "2026-09-01T10:00:00Z"}
  ],
  "devices": {"pc-1": {"name": "Desktop", "platform": "linux", "updatedAt": "2026-11-12T10:00:00Z"}}
})";
    Library library;
    std::string error;
    CHECK(Library::parse(text, library, error));

    // what is in the trash: restorable ones only, newest deletion first; a tombstone from before deletedAt existed is timed by updatedAt
    std::vector<TrashedGame> trash = library.trash();
    CHECK_EQ(trash.size(), static_cast<size_t>(3));
    CHECK_EQ(trash[0].id, std::string("g-legacy"));
    CHECK_EQ(trash[1].id, std::string("g-recent"));
    CHECK_EQ(trash[2].id, std::string("g-old"));
    CHECK_EQ(trash[1].name, std::string("Celeste"));
    CHECK_EQ(static_cast<long long>(trash[1].deleted_at), static_cast<long long>(parse_time("2026-12-13T10:00:00Z")));
    CHECK_EQ(static_cast<long long>(trash[1].expires_at - trash[1].deleted_at), 30LL * 24 * 3600);
    CHECK(library.games().size() == 1 && library.games()[0].id == "g-live");     // the trash is not in the library

    // delete: a tombstone that keeps the settings; deleting twice changes nothing; an unknown game is refused
    CHECK(library.delete_game("g-live", NOW, error));
    const Json deleted = parse_json(library.dump());
    const Json &node = deleted.get("games").items()[0];
    CHECK(node.get("deleted").boolean() && node.get("deletedAt").str() == NOW && node.get("updatedAt").str() == NOW);
    CHECK_EQ(node.get("devices").get("pc-1").get("paths").get("saves").str(), std::string("/home/me/saves"));   // its settings are still there
    CHECK(library.games().empty());
    CHECK(!library.delete_game("g-live", "2026-12-18T11:00:00.000Z", error) && error.empty());
    CHECK(parse_json(library.dump()).get("games").items()[0].get("deletedAt").str() == NOW);
    CHECK(!library.delete_game("nope", NOW, error) && !error.empty());

    // renaming: Carryover's editor; a second identical rename changes nothing, and a game needs a name
    error.clear();
    CHECK(!library.rename_game("nope", "Other", NOW, error) && !error.empty());
    error.clear();
    CHECK(!library.rename_game("g-live", "", NOW, error) && !error.empty());
    error.clear();

    // restore: the settings are as they were; a game that is not in the trash changes nothing; one whose settings are gone is refused
    CHECK(library.restore_game("g-live", "2026-12-18T12:00:00.000Z", error));
    const Json restored = parse_json(library.dump());
    const Json &back = restored.get("games").items()[0];
    CHECK(!back.has("deleted") && !back.has("deletedAt") && back.get("updatedAt").str() == "2026-12-18T12:00:00.000Z");
    CHECK_EQ(back.get("devices").get("pc-1").get("paths").get("saves").str(), std::string("/home/me/saves"));
    CHECK(library.games().size() == 1);
    CHECK(!library.restore_game("g-live", NOW, error) && error.empty());
    CHECK(!library.restore_game("g-gone", NOW, error) && error.find("deleted for good") != std::string::npos);
    error.clear();

    // deleted for good: only what identifies the game stays (and the time it was deleted, when it was already in the trash)
    CHECK(library.delete_game_forever("g-recent", NOW, error));
    const Json forever = parse_json(library.dump());
    const Json *tomb = nullptr;
    for (const Json &g : forever.get("games").items()) { if (g.get("id").str() == "g-recent") { tomb = &g; } }
    CHECK(tomb != nullptr);
    if (tomb)
    {
        CHECK(tomb->get("deleted").boolean() && tomb->get("name").str() == "Celeste" && tomb->get("devices").members().empty() && !tomb->has("slots"));
        CHECK_EQ(tomb->get("deletedAt").str(), std::string("2026-12-13T10:00:00Z"));
        CHECK_EQ(tomb->get("createdAt").str(), std::string("2026-11-13T10:00:00Z"));
        CHECK_EQ(tomb->get("updatedAt").str(), NOW);
    }
    CHECK(!library.delete_game_forever("g-recent", NOW, error));                   // already gone: nothing to do
    CHECK(library.trash().size() == 2);
    CHECK(!library.restore_game("g-recent", NOW, error) && !error.empty());
    error.clear();

    // a live game deleted for good takes the time of the deletion
    CHECK(library.delete_game_forever("g-live", NOW, error));
    const Json liveForever = parse_json(library.dump());
    for (const Json &g : liveForever.get("games").items()) { if (g.get("id").str() == "g-live") { CHECK_EQ(g.get("deletedAt").str(), NOW); } }

    // expiry: what has been in the trash longer than 30 days loses its settings; the rest stays; unknown fields go with the settings
    CHECK(library.expire_trash(NOW, error));
    trash = library.trash();
    CHECK(trash.size() == 1 && trash[0].id == "g-legacy");
    const Json expired = parse_json(library.dump());
    for (const Json &g : expired.get("games").items())
    {
        if (g.get("id").str() == "g-old") { CHECK(g.get("deleted").boolean() && g.get("devices").members().empty() && !g.has("futureField") && g.get("deletedAt").str() == "2026-10-28T10:00:00Z"); }
    }
    CHECK(!library.expire_trash(NOW, error));                                      // nothing more to expire
    // exactly 30 days is still kept; one second more is not
    Library edge;
    CHECK(Library::parse(R"({"version":2,"games":[{"id":"e","name":"E","slots":[{"key":"s","label":"s"}],"deleted":true,"deletedAt":"2026-11-18T10:00:00Z","devices":{"p":{"deviceName":"P","paths":{}}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-18T10:00:00Z"}]})", edge, error));
    CHECK(!edge.expire_trash("2026-12-18T10:00:00.000Z", error) && edge.trash().size() == 1);
    CHECK(edge.expire_trash("2026-12-18T10:00:01.000Z", error) && edge.trash().empty());
}

// Cloud saves of games that are gone: Carryover's "Leftover cloud saves" and the deletion of a game's saves together with it.
void test_carryover_leftovers()
{
    const std::string NOW = "2026-12-18T10:00:00.000Z";
    const DeviceRef ME{"hh-1", "RG34XX SP", "linux"};
    const char *LIVE = "11111111-1111-4111-8111-111111111111", *GONE = "22222222-2222-4222-8222-222222222222", *TRASHED = "33333333-3333-4333-8333-333333333333",
               *UNKNOWN = "44444444-4444-4444-8444-444444444444", *EMU_GAME = "55555555-5555-4555-8555-555555555555";
    const std::string text = std::string(R"({"version":2,"games":[
      {"id":")") + LIVE + R"(","name":"Stardew Valley","slots":[{"key":"saves","label":"Saves"}],"devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/s"}}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z",
       "emulators":[{"emulatorId":"eden","slots":[{"key":"saves","label":"Saves"}]}]},
      {"id":")" + GONE + R"(","name":"Hades","deleted":true,"deletedAt":"2026-10-01T10:00:00Z","devices":{},"createdAt":"2026-09-01T10:00:00Z","updatedAt":"2026-10-01T10:00:00Z"},
      {"id":")" + TRASHED + R"(","name":"Celeste","slots":[{"key":"saves","label":"Saves"}],"deleted":true,"deletedAt":"2026-12-10T10:00:00Z","devices":{"pc-1":{"deviceName":"Desktop","paths":{"saves":"/c"}}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-12-10T10:00:00Z"},
      {"id":")" + EMU_GAME + R"(","name":"Mario Kart","emulators":[{"emulatorId":"eden","slots":[{"key":"saves","label":"Saves"}]}],"devices":{"pc-1":{"deviceName":"Desktop","emulators":{"eden":{"paths":{"saves":"/e"}}}}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"}],
     "emulators":[{"id":"eden","name":"Eden","devices":{"pc-1":{}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"},
                  {"id":"old","name":"Old Emu","deleted":true,"deletedAt":"2026-12-10T10:00:00Z","devices":{"pc-1":{}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-12-10T10:00:00Z"},
                  {"id":"dead","name":"Dead Emu","deleted":true,"deletedAt":"2026-09-10T10:00:00Z","devices":{},"createdAt":"2026-08-01T10:00:00Z","updatedAt":"2026-09-10T10:00:00Z"}],
     "devices":{"pc-1":{"name":"Desktop","platform":"linux"}}})";
    Library library;
    std::string error;
    CHECK(Library::parse(text, library, error));

    MemoryFiles disk;
    disk.roots.insert("/cloud");
    FolderCloud cloud(disk, "/cloud");
    auto manifest = [&](const std::string &key, const std::string &slot, const std::string &time)
    {
        Manifest m;
        m.revision = "r"; m.device = "pc-1"; m.device_name = "Desktop"; m.time = time;
        m.files[slot + "/a.sav"] = FileInfo{10, std::string(64, 'a'), time, 0};
        m.files[slot + "/b.sav"] = FileInfo{5, std::string(64, 'b'), time, 0};
        disk.put("/cloud", "games/" + key + "/manifest.json", write_manifest(m));
        disk.put("/cloud", "games/" + key + "/current/" + slot + "/a.sav", "0123456789");
    };
    manifest(LIVE, "saves", "2026-12-01T10:00:00Z");
    manifest(std::string(LIVE) + ".eden", "saves", "2026-12-01T10:00:00Z");
    manifest(GONE, "saves", "2026-11-20T10:00:00Z");
    disk.put("/cloud", std::string("games/") + GONE + "/backups/2026-11-20T10-00-00Z_pc-1_cloud.zip", "zip");
    disk.put("/cloud", std::string("games/") + GONE + "/backups/2026-11-19T10-00-00Z_pc-1_cloud.zip", "zip");
    manifest(TRASHED, "saves", "2026-12-09T10:00:00Z");                     // in the trash: needed for a restore, so not a leftover
    disk.put("/cloud", std::string("games/") + UNKNOWN + "/current/Profiles/p.sav", "x");   // no manifest, a game the library never heard of
    manifest(std::string(EMU_GAME) + ".eden", "saves", "2026-12-05T10:00:00Z");
    manifest(std::string(EMU_GAME) + ".gone", "saves", "2026-12-06T10:00:00Z");   // an emulator profile the game no longer has
    manifest(std::string(EMU_GAME) + ".old", "saves", "2026-12-07T10:00:00Z");    // ... whose emulator is in the trash
    manifest(std::string(EMU_GAME) + ".dead", "saves", "2026-12-08T10:00:00Z");   // ... whose emulator is gone for good
    manifest(EMU_GAME, "saves", "2026-12-04T10:00:00Z");                    // an emulator-only game has no folder of its own: a leftover

    // which folders are leftovers, and what is known about each
    CHECK(!library.is_leftover(LIVE) && !library.is_leftover(std::string(LIVE) + ".eden") && !library.is_leftover(TRASHED) && !library.is_leftover(std::string(EMU_GAME) + ".eden"));
    CHECK(library.is_leftover(GONE) && library.is_leftover(UNKNOWN) && library.is_leftover(std::string(EMU_GAME) + ".gone") && library.is_leftover(EMU_GAME));
    std::vector<Leftover> leftovers;
    CHECK(list_leftovers(cloud, library, leftovers, error));
    std::vector<std::string> keys;
    for (const Leftover &l : leftovers) { keys.push_back(l.key); }
    CHECK_EQ(leftovers.size(), static_cast<size_t>(6));
    CHECK_EQ(keys[0], std::string(EMU_GAME) + ".dead");                    // newest sync first
    CHECK_EQ(keys.back(), std::string(UNKNOWN));                           // no manifest: unknown time, last
    for (const Leftover &l : leftovers)
    {
        if (l.key == GONE)
        {
            CHECK(l.game_name == "Hades" && l.emulator_id.empty() && l.slots == std::vector<std::string>{"saves"} && l.files == 2 && l.bytes == 15 && l.backups == 2);
            CHECK_EQ(static_cast<long long>(l.time), static_cast<long long>(parse_time("2026-11-20T10:00:00Z")));
        }
        if (l.key == std::string(EMU_GAME) + ".gone") { CHECK(l.game_name == "Mario Kart" && l.emulator_id == "gone" && l.emulator_name.empty()); }
        if (l.key == std::string(EMU_GAME) + ".old") { CHECK(l.emulator_name == "Old Emu"); }
        if (l.key == UNKNOWN) { CHECK(l.game_name.empty() && l.slots == std::vector<std::string>{"Profiles"} && l.files == 0); }
    }

    // every folder a game's saves are in: its own, its emulators', and any found by listing
    std::vector<std::string> all;
    CHECK(save_keys_of(cloud, library, EMU_GAME, all, error));
    CHECK_EQ(all.size(), static_cast<size_t>(5));                         // bare, .eden, .gone, .old, .dead
    CHECK(save_keys_of(cloud, library, LIVE, all, error) && all == (std::vector<std::string>{LIVE, std::string(LIVE) + ".eden"}));
    CHECK(!valid_save_key("") && !valid_save_key("..") && !valid_save_key("a/b") && !valid_save_key("a\\b") && valid_save_key(std::string(LIVE) + ".eden"));
    CHECK(!purge_saves(cloud, {"../x"}, error) && !error.empty());
    error.clear();

    // restore: a game the library forgot comes back under its old id with the slots found in the cloud; this device has an entry and no folder yet
    std::string id;
    CHECK(restore_leftover_saves(cloud, library, ME, UNKNOWN, NOW, id, error) && id == UNKNOWN);
    GameInfo restored;
    CHECK(library.game(UNKNOWN, restored) && restored.name.rfind("Recovered game 44444444", 0) == 0 && restored.slots.size() == 1 && restored.slots[0].key == "Profiles");
    CHECK(library.set_up_on(UNKNOWN, "hh-1") == false && library.device_paths(UNKNOWN, "hh-1", "").empty());
    CHECK(!library.is_leftover(UNKNOWN));
    CHECK(!restore_leftover_saves(cloud, library, ME, UNKNOWN, NOW, id, error) && error.find("uses these saves") != std::string::npos);   // not any more
    error.clear();
    // a game deleted for good comes back under its name; its tombstone is no longer deleted
    CHECK(restore_leftover_saves(cloud, library, ME, GONE, NOW, id, error) && library.game(GONE, restored) && restored.name == "Hades" && !restored.deleted && restored.slots.size() == 1);
    // an emulator profile is added to the game again; an emulator in the trash comes back with it; one gone for good cannot
    CHECK(restore_leftover_saves(cloud, library, ME, std::string(EMU_GAME) + ".gone", NOW, id, error) == false && error.find("no longer exists") != std::string::npos);
    error.clear();
    CHECK(restore_leftover_saves(cloud, library, ME, std::string(EMU_GAME) + ".old", NOW, id, error) && id == EMU_GAME);
    EmulatorInfo emulator;
    CHECK(library.emulator_by_id("old", emulator) && emulator.name == "Old Emu");
    CHECK(!library.is_leftover(std::string(EMU_GAME) + ".old"));
    CHECK(!restore_leftover_saves(cloud, library, ME, std::string(EMU_GAME) + ".dead", NOW, id, error) && error.find("deleted for good") != std::string::npos);
    error.clear();
    // a folder that was deleted from another device since the list was read must not make an empty game
    disk.data.erase("/cloud/games/" + std::string(EMU_GAME) + "/manifest.json");
    disk.data.erase("/cloud/games/" + std::string(EMU_GAME) + "/current/saves/a.sav");
    CHECK(!restore_leftover_saves(cloud, library, ME, EMU_GAME, NOW, id, error) && error.find("no longer exist") != std::string::npos);
    error.clear();

    // purge: the folders are gone; the others stay
    CHECK(purge_saves(cloud, {std::string(EMU_GAME) + ".gone", std::string(EMU_GAME) + ".dead"}, error));
    CHECK(disk.data.count("/cloud/games/" + std::string(EMU_GAME) + ".gone/manifest.json") == 0 && disk.data.count("/cloud/games/" + std::string(EMU_GAME) + ".dead/current/saves/a.sav") == 0);
    CHECK(disk.data.count("/cloud/games/" + std::string(LIVE) + "/manifest.json") == 1);
    CHECK(purge_saves(cloud, {std::string(EMU_GAME) + ".gone"}, error));   // already gone: still fine
}

// Forgetting a device and taking over an earlier install's settings (Carryover's Devices page).
void test_carryover_devices_edit()
{
    const std::string THEN = "2026-12-01T10:00:00.000Z", NOW = "2026-12-18T10:00:00.000Z", LATER = "2026-12-19T10:00:00.000Z";
    const std::string text = R"({"version":2,"games":[
      {"id":"g1","name":"Stardew","slots":[{"key":"saves","label":"Saves"}],"devices":{
         "old-hh":{"deviceName":"RG34XX SP","paths":{"saves":"/old"},"updatedAt":"2026-11-01T10:00:00Z"},
         "new-hh":{"deviceName":"RG34XX SP","paths":{"saves":"/new"},"updatedAt":"2026-12-05T10:00:00Z"},
         "pc-1":{"deviceName":"Desktop","paths":{"saves":"/pc"},"updatedAt":"2026-11-02T10:00:00Z"}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-02T10:00:00Z"},
      {"id":"g2","name":"Celeste","slots":[{"key":"saves","label":"Saves"}],"devices":{
         "old-hh":{"deviceName":"RG34XX SP","paths":{"saves":"/celeste"},"updatedAt":"2026-11-03T10:00:00Z"}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-03T10:00:00Z"}],
     "emulators":[{"id":"eden","name":"Eden","devices":{"old-hh":{"exe":"/e","updatedAt":"2026-11-04T10:00:00Z"},"pc-1":{"exe":"/p","updatedAt":"2026-11-04T10:00:00Z"}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-04T10:00:00Z"}],
     "devices":{"old-hh":{"name":"RG34XX SP","platform":"linux","updatedAt":"2026-11-03T10:00:00Z"},"pc-1":{"name":"Desktop","platform":"windows","updatedAt":"2026-11-02T10:00:00Z"},"new-hh":{"name":"RG34XX SP","platform":"linux","updatedAt":"2026-12-05T10:00:00Z"}}})";
    Library library;
    std::string error;
    CHECK(Library::parse(text, library, error));
    CHECK(library.has_device("old-hh") && library.has_device("pc-1") && !library.has_device("nobody"));
    CHECK_EQ(library.device_platform("pc-1"), std::string("windows"));
    CHECK(library.device_platform("nobody").empty());

    // forget: the device's settings leave every game and emulator; the record stays marked; the catalog is version 3; the others are as they were
    Library forgetting = library;
    CHECK(forgetting.forget_device("pc-1", NOW, error));
    Json doc = parse_json(forgetting.dump());
    CHECK_EQ(static_cast<int>(doc.get("version").num()), 3);
    CHECK(!doc.get("games").items()[0].get("devices").has("pc-1") && doc.get("games").items()[0].get("devices").has("old-hh"));
    CHECK(!doc.get("emulators").items()[0].get("devices").has("pc-1") && doc.get("emulators").items()[0].get("devices").has("old-hh"));
    CHECK_EQ(doc.get("devices").get("pc-1").get("forgottenAt").str(), NOW);
    CHECK(!forgetting.has_device("pc-1"));
    for (const DeviceSummary &d : forgetting.devices()) { CHECK(d.id != "pc-1"); }
    // a forgotten device that registers again is in use again, and what it writes after is kept
    CHECK(forgetting.register_device(DeviceRef{"pc-1", "Desktop", "windows"}, LATER, error) && forgetting.has_device("pc-1"));
    // forgetting an id the library never heard of still records it (Carryover's rule: it may exist in another copy); an empty id is refused
    CHECK(!forgetting.forget_device("", NOW, error) && !error.empty());
    error.clear();
    // the version is never lowered, and an older client's leftovers of a forgotten device are dropped when the catalog is read
    Library reread;
    CHECK(Library::parse(forgetting.dump(), reread, error) && parse_json(reread.dump()).get("version").num() == 3.0);
    Library back;
    CHECK(Library::parse(R"({"version":3,"games":[{"id":"g9","name":"X","slots":[{"key":"s","label":"s"}],"devices":{"gone":{"deviceName":"Gone","paths":{"s":"/x"},"updatedAt":"2026-12-01T10:00:00Z"},"fresh":{"deviceName":"Fresh","paths":{"s":"/y"},"updatedAt":"2026-12-02T10:00:00Z"}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-12-02T10:00:00Z"}],
        "devices":{"gone":{"name":"Gone","updatedAt":"2026-12-01T10:00:00Z","forgottenAt":"2026-12-10T10:00:00Z"},"fresh":{"name":"Fresh","updatedAt":"2026-12-02T10:00:00Z","forgottenAt":"2026-12-01T10:00:00Z"}}})", back, error));
    Json backDoc = parse_json(back.dump());
    CHECK(!backDoc.get("games").items()[0].get("devices").has("gone") && backDoc.get("games").items()[0].get("devices").has("fresh"));   // newer than the forgetting: kept

    // take over: where only the old install has settings they move; where both have, the newer is kept; the old install is forgotten
    Library moving = library;
    CHECK(moving.move_device("old-hh", "new-hh", NOW, error));
    doc = parse_json(moving.dump());
    const Json &g1 = doc.get("games").items()[0], &g2 = doc.get("games").items()[1];
    CHECK_EQ(g1.get("devices").get("new-hh").get("paths").get("saves").str(), std::string("/new"));      // the new install's own were newer
    CHECK(!g1.get("devices").has("old-hh"));
    CHECK_EQ(g2.get("devices").get("new-hh").get("paths").get("saves").str(), std::string("/celeste"));  // moved
    CHECK_EQ(g2.get("devices").get("new-hh").get("updatedAt").str(), NOW);                                  // and stamped now, so it wins over other copies
    CHECK_EQ(doc.get("emulators").items()[0].get("devices").get("new-hh").get("exe").str(), std::string("/e"));
    CHECK(doc.get("emulators").items()[0].get("devices").has("pc-1"));
    CHECK_EQ(doc.get("devices").get("old-hh").get("forgottenAt").str(), NOW);
    CHECK_EQ(static_cast<int>(doc.get("version").num()), 3);
    CHECK(!moving.move_device("same", "same", NOW, error) && !error.empty());
    error.clear();
    // on a tie the old install's settings win
    Library tie;
    CHECK(Library::parse(R"({"version":2,"games":[{"id":"t","name":"T","slots":[{"key":"s","label":"s"}],"devices":{"a":{"deviceName":"A","paths":{"s":"/a"},"updatedAt":"2026-11-01T10:00:00Z"},"b":{"deviceName":"B","paths":{"s":"/b"},"updatedAt":"2026-11-01T10:00:00Z"}},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"}]})", tie, error));
    CHECK(tie.move_device("a", "b", NOW, error));
    CHECK_EQ(parse_json(tie.dump()).get("games").items()[0].get("devices").get("b").get("paths").get("s").str(), std::string("/a"));
}

// The Saves card: a slot's label and filters are shared settings; a slot can be removed while the game keeps another.
void test_carryover_slots_edit()
{
    const std::string NOW = "2026-12-18T10:00:00.000Z";
    const std::string text = R"({"version":2,"games":[{"id":"g1","name":"Stardew","slots":[{"key":"saves","label":"Saves"},{"key":"mods","label":"Mods","include":["*.json"]}],
      "devices":{"me":{"deviceName":"Me","paths":{"saves":"/s","mods":"/m"},"updatedAt":"2026-11-01T10:00:00Z"},"pc":{"deviceName":"PC","paths":{"saves":"/pcs","mods":"/pcm"},"updatedAt":"2026-11-01T10:00:00Z"}},
      "createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"}]})";
    Library library;
    std::string error;
    CHECK(Library::parse(text, library, error));
    Library edited = library;
    CHECK(edited.edit_slot("g1", "", "saves", "Farm saves", {"*.sav"}, {"*.log"}, NOW, error));
    Json doc = parse_json(edited.dump());
    const Json &game = doc.get("games").items()[0];
    CHECK_EQ(game.get("slots").items()[0].get("key").str(), std::string("saves"));
    CHECK_EQ(game.get("slots").items()[0].get("label").str(), std::string("Farm saves"));
    CHECK_EQ(game.get("slots").items()[0].get("include").items()[0].str(), std::string("*.sav"));
    CHECK_EQ(game.get("slots").items()[0].get("exclude").items()[0].str(), std::string("*.log"));
    CHECK_EQ(game.get("slots").items()[1].get("label").str(), std::string("Mods"));      // the other slot is as it was
    CHECK_EQ(game.get("updatedAt").str(), NOW);                                         // a shared setting changed
    CHECK(!edited.edit_slot("g1", "", "saves", "Farm saves", {"*.sav"}, {"*.log"}, "2027-01-01T00:00:00.000Z", error) && error.empty());   // no change: nothing written
    CHECK_EQ(parse_json(edited.dump()).get("games").items()[0].get("updatedAt").str(), NOW);
    CHECK(!edited.edit_slot("g1", "", "nope", "x", {}, {}, NOW, error) && !error.empty());
    error.clear();
    // clearing the filters takes them out of the file; an empty label falls back to the key (as Carryover shows it)
    CHECK(edited.edit_slot("g1", "", "saves", "", {}, {}, NOW, error));
    doc = parse_json(edited.dump());
    CHECK(!doc.get("games").items()[0].get("slots").items()[0].has("include") && doc.get("games").items()[0].get("slots").items()[0].get("label").str() == "saves");

    Library removing = library;
    CHECK(removing.remove_slot("g1", "", "mods", DeviceRef{"me", "Me", "linux"}, NOW, error));
    doc = parse_json(removing.dump());
    const Json &left = doc.get("games").items()[0];
    CHECK_EQ(left.get("slots").items().size(), static_cast<size_t>(1));
    CHECK(!left.get("devices").get("me").get("paths").has("mods") && left.get("devices").get("me").get("paths").has("saves"));
    CHECK_EQ(left.get("devices").get("me").get("updatedAt").str(), NOW);
    CHECK(left.get("devices").get("pc").get("paths").has("mods"));                       // other devices' folders are left alone
    CHECK_EQ(left.get("devices").get("pc").get("updatedAt").str(), std::string("2026-11-01T10:00:00Z"));
    CHECK(!removing.remove_slot("g1", "", "saves", DeviceRef{"me", "Me", "linux"}, NOW, error) && !error.empty());   // the last one stays
    error.clear();
    CHECK(!removing.remove_slot("g1", "", "mods", DeviceRef{"me", "Me", "linux"}, NOW, error) && !error.empty());    // already gone
}


// Several save locations: registration picks one and keeps the others' folders, a slot can be added with a folder, profiles have slots of their own.
void test_carryover_several_slots()
{
    const std::string NOW = "2026-12-18T10:00:00.000Z";
    const std::string text = R"({"version":2,"games":[{"id":"g1","name":"Stardew","storeAppId":"413150","slots":[{"key":"saves","label":"Saves"},{"key":"mods","label":"Mods"}],
      "devices":{"me":{"deviceName":"Me","paths":{"mods":"/m"},"updatedAt":"2026-11-01T10:00:00Z"}},
      "emulators":[{"emulatorId":"eden","slots":[{"key":"nand","label":"Nand"},{"key":"sd","label":"SD"}]},{"emulatorId":"yuzu","shareWith":"eden"}],
      "createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"}],
     "emulators":[{"id":"eden","name":"Eden","devices":{},"createdAt":"2026-11-01T10:00:00Z","updatedAt":"2026-11-01T10:00:00Z"}],
     "devices":{"me":{"name":"Me","platform":"linux","updatedAt":"2026-11-01T10:00:00Z"}}})";
    Library library;
    std::string error;
    CHECK(Library::parse(text, library, error));
    const DeviceRef me{"me", "Me", "linux"};

    // registering a game with several slots: the slot this device already has a folder for is the one it syncs, the others come with their folders
    Registration reg;
    GameSpec spec;
    spec.name = "Stardew"; spec.store_app_id = "413150"; spec.save_path = "/mods-here"; spec.group = Group::PcCompatible;
    CHECK(register_game(library, me, spec, false, NOW, reg, error));
    CHECK_EQ(reg.slot.key, std::string("mods"));
    CHECK_EQ(reg.others.size(), static_cast<size_t>(1));
    CHECK_EQ(reg.others[0].key, std::string("saves"));
    CHECK(reg.other_paths.empty());
    CHECK_EQ(library.device_paths("g1", "me", "").at("mods"), std::string("/mods-here"));
    // another slot's folder is set without touching the first; registering again keeps both
    CHECK(library.set_slot_path("g1", me, "", "saves", "/farm", NOW, error));
    CHECK(!library.set_slot_path("g1", me, "", "saves", "/farm", NOW, error) && error.empty());
    CHECK_EQ(library.device_paths("g1", "me", "").size(), static_cast<size_t>(2));
    Registration again;
    spec.slot_key = "mods";   // a device that registered before says which slot it syncs (the app remembers it): both slots have a folder now
    CHECK(register_game(library, me, spec, false, NOW, again, error));
    CHECK_EQ(again.other_paths.at("saves"), std::string("/farm"));
    CHECK_EQ(library.device_paths("g1", "me", "").at("saves"), std::string("/farm"));
    CHECK(library.set_slot_path("g1", me, "", "saves", "", NOW, error));
    CHECK(library.device_paths("g1", "me", "").count("saves") == 0);

    // a slot is added with its folder; its key is its name as a word, made unique
    std::string key;
    CHECK(library.add_slot("g1", "", "Mod Settings!", me, "/ms", NOW, key, error));
    CHECK_EQ(key, std::string("mod-settings"));
    CHECK(library.add_slot("g1", "", "Mod settings", me, "/ms2", NOW, key, error));
    CHECK_EQ(key, std::string("mod-settings-2"));
    CHECK_EQ(library.slots_of("g1", "").size(), static_cast<size_t>(4));
    CHECK_EQ(library.device_paths("g1", "me", "").at("mod-settings-2"), std::string("/ms2"));
    CHECK(!library.add_slot("g1", "", "", me, "/x", NOW, key, error) && !error.empty());
    error.clear();

    // an emulator's profile has its own slots; a profile that shares has the other's
    CHECK_EQ(library.slots_of("g1", "eden").size(), static_cast<size_t>(2));
    CHECK_EQ(library.slots_of("g1", "yuzu").size(), static_cast<size_t>(2));
    CHECK(library.edit_slot("g1", "yuzu", "sd", "Memory card", {}, {}, NOW, error));
    CHECK_EQ(library.slots_of("g1", "eden")[1].label, std::string("Memory card"));
    CHECK_EQ(library.slots_of("g1", "").size(), static_cast<size_t>(4));   // the game's own slots are not the profile's
    CHECK(library.add_slot("g1", "eden", "Shaders", me, "/shaders", NOW, key, error));
    CHECK_EQ(library.device_paths("g1", "me", "eden").at("shaders"), std::string("/shaders"));
    CHECK(library.device_paths("g1", "me", "").count("shaders") == 0);
    CHECK(library.remove_slot("g1", "eden", "shaders", me, NOW, error));
    CHECK(library.device_paths("g1", "me", "eden").empty());
    CHECK(!library.edit_slot("g1", "nobody", "x", "x", {}, {}, NOW, error) && !error.empty());
}
