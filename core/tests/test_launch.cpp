// Starting a game: Carryover's way of splitting a command line, the settings a device keeps in library.json, and what they make.
#include "gss/carryover_library.hpp"
#include "gss/launch.hpp"
#include "test.hpp"

using namespace gss;
using namespace gss::carryover;

namespace
{
    std::vector<std::string> split(const std::string &text, bool &ok)
    {
        std::vector<std::string> out;
        std::string error;
        ok = split_args(text, out, error);
        return out;
    }

    const char *LIBRARY = R"({
  "version": 2,
  "games": [
    {"id": "11111111-2222-4333-8444-555555555555", "name": "Stardew Valley", "storeAppId": "413150", "art": {"hero": "h.png"},
     "slots": [{"key": "saves", "label": "Saves"}],
     "devices": {"pc-1": {"deviceName": "Desktop", "paths": {"saves": "{appdata}/Saves"}, "launchMode": "steamwrap", "exe": "/games/stardew", "args": "-fast", "updatedAt": "2026-11-12T10:00:00Z", "futureField": 7}},
     "createdAt": "2026-11-12T10:00:00Z", "updatedAt": "2026-11-12T10:00:00Z"},
    {"id": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee", "name": "Mario Kart 8",
     "emulators": [{"emulatorId": "99999999-8888-4777-8666-555555555555", "slots": [{"key": "saves", "label": "Saves"}]}],
     "devices": {"pc-1": {"deviceName": "Desktop", "launchMode": "direct", "emulators": {"99999999-8888-4777-8666-555555555555": {"rom": "/roms/mk8.xci", "paths": {"saves": "/eden/save"}}}, "updatedAt": "2026-11-14T10:00:00Z"}},
     "createdAt": "2026-11-14T10:00:00Z", "updatedAt": "2026-11-14T10:00:00Z"}
  ],
  "emulators": [{"id": "99999999-8888-4777-8666-555555555555", "name": "Eden", "preset": "eden", "devices": {"pc-1": {"exe": "/apps/eden", "args": "-g {rom}", "updatedAt": "2026-11-14T10:00:00Z"}}, "createdAt": "2026-11-14T10:00:00Z", "updatedAt": "2026-11-14T10:00:00Z"}],
  "devices": {"pc-1": {"name": "Desktop", "platform": "linux", "updatedAt": "2026-11-12T10:00:00Z"}}
})";
    const char *STARDEW = "11111111-2222-4333-8444-555555555555";
    const char *KART    = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
    const char *EDEN    = "99999999-8888-4777-8666-555555555555";
    const DeviceRef HANDHELD{"handheld-1", "RG34XX SP", "linux"};
    const std::string NOW = "2026-11-27T10:00:00.000Z";
}

void test_launch()
{
    // ---- splitting a command line, as Carryover's launcher.SplitArgs does (the Go test checks the same strings against the real function) ----
    bool ok = false;
    CHECK(split("", ok).empty() && ok);
    CHECK(split("   ", ok).empty() && ok);
    CHECK((split("a b  c", ok) == std::vector<std::string>{"a", "b", "c"}) && ok);
    CHECK((split("-g \"My Game.sh\" --flag", ok) == std::vector<std::string>{"-g", "My Game.sh", "--flag"}) && ok);
    CHECK((split("'single quoted' x", ok) == std::vector<std::string>{"single quoted", "x"}) && ok);
    CHECK((split("say \"he said \\\"hi\\\"\"", ok) == std::vector<std::string>{"say", "he said \"hi\""}) && ok);     // a backslash escapes a quote inside double quotes
    CHECK((split("\"c:\\\\dir\\\\x\"", ok) == std::vector<std::string>{"c:\\dir\\x"}) && ok);                         // and a backslash
    CHECK((split("\"a\\nb\"", ok) == std::vector<std::string>{"a\\nb"}) && ok);                                      // any other backslash stays
    split("'it\\'s'", ok);
    CHECK(!ok);                                                                                                      // no escapes inside single quotes: the quote ends the word, and the last one is left open
    CHECK((split("'it\\' s", ok) == std::vector<std::string>{"it\\", "s"}) && ok);
    CHECK((split("\"\" x", ok) == std::vector<std::string>{"", "x"}) && ok);                                          // an empty quoted word is a word
    CHECK((split("a\"b c\"d", ok) == std::vector<std::string>{"ab cd"}) && ok);
    CHECK((split("tab\tsep\nnl", ok) == std::vector<std::string>{"tab", "sep", "nl"}) && ok);
    split("unterminated \"quote", ok);
    CHECK(!ok);
    std::vector<std::string> keep{"stale"};
    std::string error;
    CHECK(!split_args("'open", keep, error) && keep.empty() && error.find("unterminated") != std::string::npos);

    CHECK_EQ(expand_launch_path("{home}/ports/x.sh", "/root"), std::string("/root/ports/x.sh"));
    CHECK_EQ(expand_launch_path("~/ports", "/root"), std::string("/root/ports"));
    CHECK_EQ(expand_launch_path("~", "/root"), std::string("/root"));
    CHECK_EQ(expand_launch_path("~user/x", "/root"), std::string("~user/x"));
    CHECK_EQ(expand_launch_path("{home}/x", ""), std::string("{home}/x"));                 // no home known: left as written
    CHECK_EQ(expand_launch_path("{rom}", "/root"), std::string("{rom}"));

    LaunchSpec title;
    title.exe = "switch:0100E65002BB8000";
    CHECK_EQ(title.switch_title(), std::string("0100E65002BB8000"));
    title.exe = "switch:0100E65002BB800";      // one digit short
    CHECK(title.switch_title().empty());
    title.exe = "switch:0100E65002BB800G";
    CHECK(title.switch_title().empty());
    title.exe = "/bin/switch:0100E65002BB8000";
    CHECK(title.switch_title().empty());

    LaunchSpec nro;
    nro.exe = "sdmc:/switch/port/Port.NRO";
    CHECK(nro.homebrew() && nro.switch_title().empty());
    nro.exe = "/switch/port/port.nro";
    CHECK(nro.homebrew());
    nro.exe = "/switch/port/port.nrox";
    CHECK(!nro.homebrew());
    nro.exe = ".nro";
    CHECK(!nro.homebrew());                                    // nothing before the extension
    nro.exe = "/home/me/ports/Game.sh";
    CHECK(!nro.homebrew());
    nro.exe = "switch:0100E65002BB8000";
    CHECK(!nro.homebrew());

    // ---- what a device's settings make ----
    LaunchSpec spec;
    LaunchConfig game;
    game.exe = "{home}/ports/Stardew.sh";
    game.args = "--fullscreen \"two words\"";
    game.work_dir = "{home}/ports";
    game.env["SDL_VIDEODRIVER"] = "kmsdrm";
    game.wait_process = "stardew";
    CHECK(make_launch_spec(game, nullptr, "/root", spec, error));
    CHECK_EQ(spec.exe, std::string("/root/ports/Stardew.sh"));
    CHECK((spec.args == std::vector<std::string>{"--fullscreen", "two words"}));
    CHECK_EQ(spec.work_dir, std::string("/root/ports"));
    CHECK_EQ(spec.env.at("SDL_VIDEODRIVER"), std::string("kmsdrm"));
    CHECK_EQ(spec.wait_process, std::string("stardew"));
    CHECK(!make_launch_spec(LaunchConfig{}, nullptr, "/root", spec, error) && error.find("no way to start") != std::string::npos);
    game.args = "\"broken";
    CHECK(!make_launch_spec(game, nullptr, "/root", spec, error) && error.find("unterminated") != std::string::npos);

    LaunchConfig titleConfig;
    titleConfig.exe = "switch:0100E65002BB8000";
    CHECK(make_launch_spec(titleConfig, nullptr, "", spec, error) && spec.switch_title() == "0100E65002BB8000");

    LaunchConfig emulator, rom;
    emulator.exe = "/apps/eden";
    emulator.args = "-f -g {rom} --extra";
    rom.rom = "{home}/roms/mk8.xci";
    CHECK(make_launch_spec(rom, &emulator, "/root", spec, error));
    CHECK_EQ(spec.exe, std::string("/apps/eden"));
    CHECK((spec.args == std::vector<std::string>{"-f", "-g", "/root/roms/mk8.xci", "--extra"}));       // {rom} is replaced where it stands
    emulator.args = "-f";
    CHECK(make_launch_spec(rom, &emulator, "/root", spec, error) && (spec.args == std::vector<std::string>{"-f", "/root/roms/mk8.xci"}));   // else the file comes last
    emulator.args = "";
    rom.rom = "";
    CHECK(make_launch_spec(rom, &emulator, "/root", spec, error) && spec.args.empty());
    const LaunchConfig noProgram;
    CHECK(!make_launch_spec(rom, &noProgram, "/root", spec, error) && error.find("emulator has no program") != std::string::npos);
    emulator.args = "{rom}{rom}";
    rom.rom = "/r";
    CHECK(make_launch_spec(rom, &emulator, "", spec, error) && (spec.args == std::vector<std::string>{"/r/r"}));   // every placeholder

    // ---- library.json: reading what Carryover wrote, and writing this device's entry without disturbing the rest ----
    Library library;
    CHECK(Library::parse(LIBRARY, library, error));
    LaunchConfig g, e;
    CHECK(library.launch_settings(STARDEW, "pc-1", "", g, e));
    CHECK(g.exe == "/games/stardew" && g.args == "-fast");
    CHECK(!library.launch_settings("nope", "pc-1", "", g, e));
    CHECK(library.launch_settings(KART, "pc-1", EDEN, g, e));
    CHECK(g.rom == "/roms/mk8.xci" && e.exe == "/apps/eden" && e.args == "-g {rom}");
    CHECK(library.launch_settings(STARDEW, "handheld-1", "", g, e) && g.empty());                  // this device has nothing yet

    LaunchConfig mine;
    mine.exe = "{home}/ports/Stardew.sh";
    mine.args = "--go";
    mine.env["A"] = "1";
    CHECK(library.set_launch(STARDEW, HANDHELD, "", mine, LaunchConfig{}, NOW, error));
    CHECK(library.launch_settings(STARDEW, "handheld-1", "", g, e) && g == mine);
    CHECK(!library.set_launch(STARDEW, HANDHELD, "", mine, LaunchConfig{}, NOW, error));            // the same again changes nothing
    CHECK(library.launch_settings(STARDEW, "pc-1", "", g, e) && g.exe == "/games/stardew");         // the PC's entry is as it was
    {
        Json doc;
        CHECK(Json::parse(library.dump(), doc));
        const Json *stardew = nullptr;
        for (const Json &candidate : doc.get("games").items()) { if (candidate.get("id").str() == STARDEW) { stardew = &candidate; } }
        CHECK(stardew != nullptr);
        CHECK_EQ(stardew->get("updatedAt").str(), std::string("2026-11-12T10:00:00Z"));            // the game's own updatedAt is not touched: only this device's entry changed
        CHECK_EQ(stardew->get("devices").get("handheld-1").get("updatedAt").str(), NOW);
        CHECK_EQ(stardew->get("devices").get("pc-1").get("futureField").num(), 7.0);               // unknown fields survive
        CHECK_EQ(stardew->get("devices").get("pc-1").get("launchMode").str(), std::string("steamwrap"));
        CHECK_EQ(stardew->get("devices").get("handheld-1").get("launchMode").str(), std::string("direct"));
        CHECK_EQ(stardew->get("art").get("hero").str(), std::string("h.png"));
    }
    // taking a field out
    LaunchConfig fewer = mine;
    fewer.args.clear();
    fewer.env.clear();
    CHECK(library.set_launch(STARDEW, HANDHELD, "", fewer, LaunchConfig{}, NOW, error));
    CHECK(library.launch_settings(STARDEW, "handheld-1", "", g, e) && g == fewer && g.args.empty() && g.env.empty());

    // an emulator profile: the rom on the game's entry for this device, the command on the emulator's entry for this device
    LaunchConfig romOnly, eden;
    romOnly.rom = "/roms/handheld/mk8.xci";
    eden.exe = "/apps/eden-arm";
    eden.args = "-g {rom}";
    CHECK(library.set_launch(KART, HANDHELD, EDEN, romOnly, eden, NOW, error));
    CHECK(library.launch_settings(KART, "handheld-1", EDEN, g, e) && g.rom == romOnly.rom && e.exe == eden.exe && e.args == eden.args);
    CHECK(library.launch_settings(KART, "pc-1", EDEN, g, e) && g.rom == "/roms/mk8.xci" && e.exe == "/apps/eden");   // the PC's are as they were
    CHECK(!library.set_launch(KART, HANDHELD, EDEN, romOnly, eden, NOW, error));
    {
        Json doc;
        CHECK(Json::parse(library.dump(), doc));
        const Json *record = nullptr;
        for (const Json &candidate : doc.get("emulators").items()) { if (candidate.get("id").str() == EDEN) { record = &candidate; } }
        CHECK(record != nullptr);
        CHECK_EQ(record->get("updatedAt").str(), std::string("2026-11-14T10:00:00Z"));            // the emulator's own record is not touched
        CHECK_EQ(record->get("devices").get("handheld-1").get("updatedAt").str(), NOW);
    }
    // only the emulator's command changing still counts as a change
    eden.args = "-f -g {rom}";
    CHECK(library.set_launch(KART, HANDHELD, EDEN, romOnly, eden, NOW, error));
    CHECK(!library.set_launch("nope", HANDHELD, "", mine, LaunchConfig{}, NOW, error) && !error.empty());
    CHECK(!library.set_launch(KART, HANDHELD, "../bad", romOnly, eden, NOW, error));
    CHECK(!library.set_launch(KART, HANDHELD, "no-such-emulator", romOnly, eden, NOW, error) && error.find("emulator is not in the library") != std::string::npos);

    // what it all makes, for each device
    LaunchConfig fromLibrary, fromEmulator;
    CHECK(library.launch_settings(KART, "handheld-1", EDEN, fromLibrary, fromEmulator));
    CHECK(make_launch_spec(fromLibrary, &fromEmulator, "/root", spec, error));
    CHECK_EQ(spec.exe, std::string("/apps/eden-arm"));
    CHECK((spec.args == std::vector<std::string>{"-f", "-g", "/roms/handheld/mk8.xci"}));
}
