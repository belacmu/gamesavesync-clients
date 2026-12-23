// One step of the Carryover interoperability test (see interop_test.go): runs this core's Carryover-layout adapter on real folders.
//   interop_driver <cloudDir> <stateDir> <deviceId> <deviceName> <game> <slot>=<savesDir> <command> [keep-local|keep-cloud]
//   interop_driver <cloudDir> <stateDir> <deviceId> <deviceName> <game> <slot>=<savesDir> register <gameName> <storeAppId> <savePath> [platform]
// commands: plan | sync | lock | unlock | register | list-backups | restore <backup name>
// register: <gameName> <storeAppId> <savePath> <pc|emulation> [emulatorName] [platform] [move]
// With GSS_RECIPE=<recipe.json> GSS_FROM=<location id> GSS_TO=<location id> the device keeps its saves in the form of the FROM location (a Switch's zlib files) and
// syncs them converted to the TO location's form (the PC's plain XML), the way a Switch device does. The slot's filters come from the shared library.json.
// Prints one line: ACTION=<none|push|pull|conflict> OK=<0|1> LOCKED=<0|1> LOCKNAME=<name> MSG=<text>
#include "gss/carryover.hpp"
#include "gss/carryover_library.hpp"
#include "gss/launch.hpp"
#include "gss/rclone.hpp"
#include "../../../shells/desktop/platform.hpp"
#include "../../testsupport/zlibcodec.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include <cstdio>
#include <cstring>

using namespace gss;

int main(int argc, char **argv)
{
    // interop_driver rclone-conf <file>: what this core reads from an rclone.conf, one tab-separated line per Drive remote (see rclone_interop_test.go).
    if (argc == 3 && std::strcmp(argv[1], "rclone-conf") == 0)
    {
        std::ifstream in(argv[2], std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        std::vector<RcloneRemote> remotes;
        std::string error;
        if (!parse_rclone_conf(text.str(), remotes, error)) { std::printf("ERROR\t%s\n", error.c_str()); return 0; }
        for (const RcloneRemote &r : remotes) { std::printf("REMOTE\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", r.name.c_str(), r.client_id.c_str(), r.client_secret.c_str(), r.refresh_token.c_str(), r.scope.c_str(), r.root_folder_id.c_str(), r.unusable.empty() ? "usable" : "unusable"); }
        return 0;
    }
    // interop_driver split-args <text>: Carryover's launcher.SplitArgs, ours: "OK=1 ARGS=<hex> <hex> ..." (each word "_" and its bytes in hex, so any byte survives), or "OK=0".
    if (argc == 4 && std::strcmp(argv[1], "merge-library") == 0)   // <mine> <theirs>: mine with theirs merged in, on stdout
    {
        auto slurp = [](const char *path) { std::ifstream in(path, std::ios::binary); std::stringstream s; s << in.rdbuf(); return s.str(); };
        gss::carryover::Library mine, theirs;
        std::string error;
        if (!gss::carryover::Library::parse(slurp(argv[2]), mine, error) || !gss::carryover::Library::parse(slurp(argv[3]), theirs, error) || !mine.merge(theirs, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        std::fputs(mine.dump().c_str(), stdout);
        return 0;
    }
    if (argc == 5 && std::strcmp(argv[1], "cover-delta") == 0)   // <library> <local folder> <cloud folder>: "up <name>" and "down <name>", one per line
    {
        std::ifstream in(argv[2], std::ios::binary); std::stringstream text; text << in.rdbuf();
        gss::carryover::Library library;
        std::string error;
        if (!gss::carryover::Library::parse(text.str(), library, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        gssdesktop::PosixFiles files;
        std::vector<FileEntry> entries;
        std::map<std::string, gss::carryover::ImageStat> local, there;
        files.list(argv[3], entries);
        for (const FileEntry &e : entries) { local[e.path] = {e.size, static_cast<double>(e.mtime)}; }
        std::vector<CloudEntry> listed;
        FolderCloud(files, argv[4]).list("covers", listed);
        for (const CloudEntry &e : listed) { if (!e.is_dir) { there[e.name] = {e.size, e.mtime}; } }
        std::vector<std::string> up, down;
        gss::carryover::cover_delta(library.images(false), local, there, up, down);
        for (const std::string &n : up) { std::printf("up %s\n", n.c_str()); }
        for (const std::string &n : down) { std::printf("down %s\n", n.c_str()); }
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "split-args") == 0)
    {
        std::vector<std::string> out;
        std::string error;
        if (!split_args(argv[2], out, error)) { std::printf("OK=0\n"); return 0; }
        std::printf("OK=1 N=%zu ARGS=", out.size());
        for (const std::string &word : out)
        {
            std::printf("_");   // so that an empty word is still a word
            for (unsigned char c : word) { std::printf("%02x", c); }
            std::printf(" ");
        }
        std::printf("\n");
        return 0;
    }
    if (argc < 8) { std::fprintf(stderr, "usage: interop_driver cloudDir stateDir deviceId deviceName game slot=dir command [resolution]\n"); return 2; }
    const std::string cloudDir = argv[1], stateDir = argv[2], deviceId = argv[3], deviceName = argv[4], game = argv[5], slotArg = argv[6], command = argv[7];
    const std::string resolutionArg = argc > 8 ? argv[8] : "";
    // The slots this device syncs: "<slot>=<dir>", several joined with "|" (a game with several save locations).
    std::vector<std::pair<std::string, std::string>> slotArgs;
    for (size_t from = 0; from <= slotArg.size();)
    {
        const size_t bar = slotArg.find('|', from);
        const std::string one = slotArg.substr(from, bar == std::string::npos ? std::string::npos : bar - from);
        const size_t at = one.find('=');
        if (at == std::string::npos) { return 2; }
        slotArgs.push_back({one.substr(0, at), one.substr(at + 1)});
        if (bar == std::string::npos) { break; }
        from = bar + 1;
    }

    // GSS_UNPACK_MEMORY=<bytes>: unpack compressed saves in that little memory, as the Switch job does.
    struct Files : gssdesktop::PosixFiles
    {
        size_t unpack_memory() const override { const char *m = std::getenv("GSS_UNPACK_MEMORY"); return m ? static_cast<size_t>(std::atol(m)) : PosixFiles::unpack_memory(); }
    } files;
    gssdesktop::SystemClock clock;
    files.make_dirs(cloudDir);
    files.make_dirs(stateDir);
    FolderCloud cloud(files, cloudDir);
    std::vector<carryover::Slot> slots;
    for (const auto &[key, dir] : slotArgs) { slots.push_back(carryover::Slot{key, dir, {}, {}}); }
    carryover::Slot &slot = slots[0];
    // The slot's filters are the game's, shared by every device: read them from library.json (the cloud key is "<game id>" or "<game id>.<emulator id>").
    {
        carryover::Library library;
        std::string libraryError;
        carryover::GameInfo info;
        if (carryover::read_library(cloud, library, libraryError) && library.game(game.substr(0, game.find('.')), info))
        {
            std::vector<carryover::SlotInfo> candidates = info.slots;
            for (const carryover::ProfileInfo &profile : info.profiles) { for (const carryover::SlotInfo &s : profile.slots) { candidates.push_back(s); } }
            for (carryover::Slot &mine : slots) { for (const carryover::SlotInfo &s : candidates) { if (s.key == mine.key) { mine.include = s.include; mine.exclude = s.exclude; break; } } }
        }
    }
    gss::Recipe recipe;
    gss::ZlibCodec zlibCodec;
    if (const char *recipePath = std::getenv("GSS_RECIPE"))
    {
        std::ifstream in(recipePath);
        std::stringstream text; text << in.rdbuf();
        std::string recipeError;
        if (!gss::parse_recipe(text.str(), recipe, recipeError)) { std::fprintf(stderr, "recipe: %s\n", recipeError.c_str()); return 2; }
        const char *from = std::getenv("GSS_FROM"), *to = std::getenv("GSS_TO");
        if (from && to) { slot.to_cloud = recipe.find_transform(from, to); slot.from_cloud = recipe.find_transform(to, from); }
    }
    carryover::Syncer syncer(cloud, files, clock, carryover::Device{deviceId, deviceName}, stateDir, 3, &zlibCodec);

    if (command == "register")
    {
        if (argc < 12) { return 2; }
        carryover::Registration reg;
        std::string error;
        const carryover::DeviceRef device{deviceId, deviceName, argc > 13 ? argv[13] : ""};
        carryover::GameSpec spec;
        spec.name = argv[8]; spec.store_app_id = argv[9]; spec.save_path = argv[10];
        spec.group = std::string(argv[11]) == "pc" ? carryover::Group::PcCompatible : carryover::Group::Emulation;
        spec.emulator = carryover::EmulatorSpec{argc > 12 ? argv[12] : "", "", {}};
        if (spec.emulator.name.rfind("Nintendo Switch", 0) == 0) { spec.emulator.platforms = {"switch"}; }   // a console is not run on a PC
        const bool move = argc > 14 && std::string(argv[14]) == "move";
        const std::string now = carryover::format_time(clock.now());
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e) { return carryover::register_game(library, device, spec, move, now, reg, e); }, error);
        std::printf("OK=%d GAME=%s KEY=%s SLOT=%s CREATED=%d EMULATOR=%s MSG=%s\n", ok ? 1 : 0, reg.game_id.c_str(), reg.cloud_key.c_str(), reg.slot.key.c_str(), reg.created ? 1 : 0, reg.emulator_id.c_str(), error.c_str());
        return 0;
    }
    // set-launch <game id> <emulator id or -> <exe> <args> <work dir> <wait process> <rom> <emulator exe> <emulator args>   ("-" means empty)
    if (command == "set-launch")
    {
        if (argc < 17) { return 2; }
        auto value = [&](int at) { return std::string(argv[at]) == "-" ? std::string() : std::string(argv[at]); };
        carryover::LaunchConfig mine, emulator;
        mine.exe = value(10); mine.args = value(11); mine.work_dir = value(12); mine.wait_process = value(13); mine.rom = value(14);
        emulator.exe = value(15); emulator.args = value(16);
        const std::string emulatorId = value(9);
        const carryover::DeviceRef device{deviceId, deviceName, "linux"};
        const std::string now = carryover::format_time(clock.now());
        std::string error;
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e) { library.set_launch(argv[8], device, emulatorId, mine, emulator, now, e); return e.empty(); }, error);
        std::printf("OK=%d MSG=%s\n", ok ? 1 : 0, error.c_str());
        return 0;
    }
    // trash <op> <game id>: op is delete (to the trash), restore, forever (delete for good) or expire (the trash is emptied of what is older than 30 days; the id is ignored)
    if (command == "trash")
    {
        if (argc < 10) { return 2; }
        const std::string op = argv[8], id = argv[9];
        const std::string now = carryover::format_time(clock.now());
        std::string error;
        bool changed = false;
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e)
        {
            if (op == "delete") { changed = library.delete_game(id, now, e); }
            else if (op == "restore") { changed = library.restore_game(id, now, e); }
            else if (op == "forever") { changed = library.delete_game_forever(id, now, e); }
            else if (op == "expire") { changed = library.expire_trash(now, e); }
            else { e = "unknown trash operation"; return false; }
            return e.empty();
        }, error);
        std::printf("OK=%d CHANGED=%d MSG=%s\n", ok ? 1 : 0, changed ? 1 : 0, error.c_str());
        return 0;
    }
    // forget-device <id>: removes another device's settings from the library (version 3). take-over <id>: this device takes over the settings of <id>, which is forgotten.
    if (command == "forget-device" || command == "take-over")
    {
        if (argc < 9) { return 2; }
        const std::string now = carryover::format_time(clock.now());
        std::string error;
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e)
        {
            if (command == "forget-device") { return library.forget_device(argv[8], now, e); }
            return library.move_device(argv[8], deviceId, now, e);
        }, error);
        std::printf("OK=%d MSG=%s\n", ok ? 1 : 0, error.c_str());
        return 0;
    }
    // edit-slot <game id> <key> <label> <include, comma separated> <exclude, comma separated>; remove-slot <game id> <key>: the Saves card.
    if (command == "edit-slot" || command == "remove-slot")
    {
        if (argc < 10 || (command == "edit-slot" && argc < 12)) { return 2; }
        const std::string now = carryover::format_time(clock.now());
        auto split = [](const std::string &text)
        {
            std::vector<std::string> out;
            size_t from = 0;
            while (from <= text.size())
            {
                const size_t comma = text.find(',', from);
                const std::string part = text.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
                if (!part.empty()) { out.push_back(part); }
                if (comma == std::string::npos) { break; }
                from = comma + 1;
            }
            return out;
        };
        std::string error;
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e)
        {
            if (command == "edit-slot") { return library.edit_slot(argv[8], "", argv[9], argv[10], split(argv[11]), split(argc > 12 ? argv[12] : ""), now, e); }
            return library.remove_slot(argv[8], "", argv[9], carryover::DeviceRef{deviceId, deviceName, "linux"}, now, e);
        }, error);
        std::printf("OK=%d MSG=%s\n", ok ? 1 : 0, error.c_str());
        return 0;
    }
    // leftovers: the cloud folders no game in library.json uses. save-keys <game id>: every folder that game's saves are in. Both as KEYS=a,b,c.
    if (command == "leftovers" || command == "save-keys")
    {
        carryover::Library library;
        std::string error, keys;
        if (!carryover::read_library(cloud, library, error)) { std::printf("OK=0 MSG=%s\n", error.c_str()); return 0; }
        if (command == "leftovers")
        {
            std::vector<carryover::Leftover> list;
            if (!carryover::list_leftovers(cloud, library, list, error)) { std::printf("OK=0 MSG=%s\n", error.c_str()); return 0; }
            for (const carryover::Leftover &l : list) { keys += (keys.empty() ? "" : ",") + l.key; }
        }
        else
        {
            if (argc < 9) { return 2; }
            std::vector<std::string> list;
            if (!carryover::save_keys_of(cloud, library, argv[8], list, error)) { std::printf("OK=0 MSG=%s\n", error.c_str()); return 0; }
            for (const std::string &k : list) { keys += (keys.empty() ? "" : ",") + k; }
        }
        std::printf("OK=1 KEYS=%s\n", keys.c_str());
        return 0;
    }
    // restore-leftover <key>: puts a leftover folder back in the library as this device
    if (command == "restore-leftover")
    {
        if (argc < 9) { return 2; }
        std::string error, gameId;
        const carryover::DeviceRef device{deviceId, deviceName, "linux"};
        const std::string now = carryover::format_time(clock.now());
        const bool ok = carryover::update_library(cloud, [&](carryover::Library &library, std::string &e) { return carryover::restore_leftover_saves(cloud, library, device, argv[8], now, gameId, e); }, error);
        std::printf("OK=%d GAME=%s MSG=%s\n", ok ? 1 : 0, gameId.c_str(), error.c_str());
        return 0;
    }
    if (command == "lock") { std::printf("ACTION=none OK=%d LOCKED=0 LOCKNAME= MSG=lock\n", syncer.acquire_lock(game) ? 1 : 0); return 0; }
    if (command == "unlock") { std::printf("ACTION=none OK=%d LOCKED=0 LOCKNAME= MSG=unlock\n", syncer.release_lock(game) ? 1 : 0); return 0; }

    // list-backups: the cloud's backups of the game, newest first, as "<name>|<kind>|<device>|<pinned>" joined by "," in MSG. restore <name>: puts that backup back for every device.
    if (command == "list-backups")
    {
        std::string text;
        for (const carryover::Syncer::BackupInfo &info : syncer.list_backups(game)) { text += (text.empty() ? "" : ",") + info.name + "|" + info.kind + "|" + info.device + "|" + (info.pinned ? "1" : "0"); }
        std::printf("ACTION=none OK=1 LOCKED=0 LOCKNAME= MSG=%s\n", text.c_str());
        return 0;
    }
    if (command == "restore")
    {
        if (argc < 9) { return 2; }
        const carryover::Outcome outcome = syncer.restore_backup(game, slots, argv[8]);
        std::printf("ACTION=none OK=%d LOCKED=0 LOCKNAME= MSG=%s\n", outcome.ok ? 1 : 0, outcome.message.c_str());
        return 0;
    }

    carryover::Plan plan;
    std::string error;
    if (!syncer.plan(game, slots, plan, error)) { std::printf("ACTION=none OK=0 LOCKED=0 LOCKNAME= MSG=plan failed: %s\n", error.c_str()); return 0; }
    static const char *names[] = {"none", "push", "pull", "conflict"};
    bool ok = true;
    std::string message = plan.summary;
    if (command == "sync")
    {
        carryover::Resolution resolution = carryover::Resolution::Auto;
        if (resolutionArg == "keep-local") { resolution = carryover::Resolution::KeepLocal; }
        if (resolutionArg == "keep-cloud") { resolution = carryover::Resolution::KeepCloud; }
        if (resolutionArg == "delete-cloud") { resolution = carryover::Resolution::DeleteCloud; }
        const carryover::Outcome outcome = syncer.apply(game, slots, plan, resolution);
        ok = outcome.ok;
        message = outcome.message;
    }
    std::printf("ACTION=%s OK=%d LOCKED=%d LOCKNAME=%s MSG=%s\n", names[static_cast<int>(plan.action)], ok ? 1 : 0, plan.locked_elsewhere ? 1 : 0, plan.lock.device_name.c_str(), message.c_str());
    return 0;
}
