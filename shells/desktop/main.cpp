// gss: GameSaveSync for desktop. Manual sync only.
#include "platform.hpp"
#include "../common/zlibcodec.hpp"

#include "gss/drive.hpp"
#include "gss/ed25519.hpp"
#include "gss/update.hpp"
#include "gss/version.hpp"
#include "gss/json.hpp"
#include "gss/recipe.hpp"
#include "gss/sync.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#ifndef GSS_PLATFORM
#if defined(__APPLE__)
#define GSS_PLATFORM "mac"
#elif defined(_WIN32)
#define GSS_PLATFORM "windows"
#else
#define GSS_PLATFORM "linux"
#endif
#endif

using namespace gss;
using namespace gssdesktop;

namespace
{
    struct App
    {
        std::string home;          // ~/.gss
        PosixFiles files;
        CurlHttp http;
        SystemClock clock;
        ConsoleUi ui;
        FileSecrets secrets;
        ZlibCodec codec;
        Json config = Json::object();
        std::string platform{GSS_PLATFORM};
        std::string clientFile;

        explicit App(std::string homeDir) : home(std::move(homeDir)), secrets(home + "/secrets.json") {}

        std::string read_text(const std::string &path)
        {
            std::ifstream file(path);
            std::ostringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        }

        void load_config()
        {
            const std::string text = read_text(home + "/config.json");
            if (!text.empty()) { Json::parse(text, config); }
            if (!config.is_object()) { config = Json::object(); }
        }
        bool save_config() { return files.write(home, "config.json", config.dump(true)); }

        std::string device() { return config.get("device").str().empty() ? default_device() : config.get("device").str(); }
        static std::string default_device()
        {
            char name[256] = {};
            gethostname(name, sizeof(name) - 1);
            return name[0] ? name : "desktop";
        }
        int keep() { return config.has("keep") ? static_cast<int>(config.get("keep").num(5)) : 5; }

        bool load_drive_config(DriveConfig &out, std::string &error)
        {
            std::string path = clientFile.empty() ? config.get("client_file").str() : clientFile;
            if (path.empty()) { error = "No Google client file set. Use: gss login --client /path/to/google_client.json"; return false; }
            Json json;
            if (!Json::parse(read_text(expand_home(path)), json)) { error = "Could not read the Google client file at " + path; return false; }
            const Json &installed = json.get("installed");
            out.client_id         = installed.get("client_id").str();
            out.client_secret     = installed.get("client_secret").str();
            if (out.client_id.empty() || out.client_secret.empty()) { error = "The Google client file has no client_id and client_secret"; return false; }
            return true;
        }
    };

    bool confirm(const std::string &question, bool defaultYes)
    {
        std::printf("%s %s ", question.c_str(), defaultYes ? "[Y/n]" : "[y/N]");
        std::fflush(stdout);
        std::string answer;
        if (!std::getline(std::cin, answer)) { std::printf("\n"); return false; }      // no keyboard: never assume yes
        if (answer.empty()) { return defaultYes; }
        return answer[0] == 'y' || answer[0] == 'Y';
    }

    std::string format_time(double when)
    {
        if (when <= 0) { return "unknown"; }
        const std::time_t t = static_cast<std::time_t>(when);
        std::tm local{};
        localtime_r(&t, &local);
        char buffer[32];
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local);
        return buffer;
    }

    // A game this device already knows: its recipe, the chosen location and the save root.
    struct Known
    {
        Recipe recipe;
        const Location *location{};
        std::string root;
    };

    bool load_known(App &app, const std::string &game, Known &out, std::string &error)
    {
        const Json &entry = app.config.get("games").get(game);
        if (!entry.is_object()) { error = "This device does not know the game '" + game + "'. Use: gss add <recipe.json>"; return false; }
        std::string parseError;
        if (!parse_recipe(app.read_text(app.home + "/recipes/" + game + ".json"), out.recipe, parseError)) { error = "The saved recipe is not readable: " + parseError; return false; }
        out.location = out.recipe.find_location(entry.get("location").str());
        if (!out.location) { error = "The saved location no longer exists in the recipe"; return false; }
        out.root = entry.get("root").str();
        return true;
    }

    std::unique_ptr<DriveCloud> make_drive(App &app, bool needSignIn, std::string &error)
    {
        DriveConfig config;
        if (!app.load_drive_config(config, error)) { return nullptr; }
        auto drive = std::make_unique<DriveCloud>(app.http, app.secrets, app.clock, config);
        if (needSignIn && !drive->signed_in()) { error = "Not signed in to Google Drive. Run: gss login"; return nullptr; }
        return drive;
    }

    // The cloud this device uses: Google Drive, or a plain folder (NAS, Syncthing, a mounted drive) with
    // GSS_CLOUD=folder:/path or "cloud": "folder:/path" in the config.
    struct FolderHolder
    {
        std::unique_ptr<FolderCloud> cloud;
    };

    std::unique_ptr<Cloud> make_cloud(App &app, std::string &error)
    {
        std::string choice = app.config.get("cloud").str();
        if (const char *env = std::getenv("GSS_CLOUD")) { choice = env; }
        if (choice.rfind("folder:", 0) == 0)
        {
            const std::string root = expand_home(choice.substr(7));
            if (!app.files.make_dirs(root)) { error = "Cannot use the folder " + root; return nullptr; }
            return std::make_unique<FolderCloud>(app.files, root);
        }
        return make_drive(app, true, error);
    }

    // ---- commands --------------------------------------------------------------------------------------------

    // ---- updates (the owner's machine) -------------------------------------------------------------------------

    std::string update_key_path()
    {
        const char *env = std::getenv("GSS_UPDATE_KEY");
        return env ? env : expand_home("~/.gss/update-key.hex");
    }

    bool load_update_key(uint8_t secretKey[64], std::string &error)
    {
        std::string seedHex;
        { std::ifstream in(update_key_path()); std::getline(in, seedHex); }
        uint8_t seed[32], pub[32];
        if (!from_hex(seedHex, seed, 32)) { error = "No update key at " + update_key_path() + ". Run: gss update-keygen"; return false; }
        ed25519_keypair(seed, pub, secretKey);
        return true;
    }

    int cmd_update_keygen(App &app, const std::vector<std::string> &args)
    {
        (void)app;
        const std::string path = update_key_path();
        if (std::ifstream(path).good()) { std::fprintf(stderr, "There is already a key at %s. Delete it only if you mean to lose the ability to publish updates to installed apps.\n", path.c_str()); return 1; }
        uint8_t seed[32], pub[32], secret[64];
        std::ifstream random("/dev/urandom", std::ios::binary);
        random.read(reinterpret_cast<char *>(seed), 32);
        if (!random) { std::fprintf(stderr, "Could not read random bytes.\n"); return 1; }
        ed25519_keypair(seed, pub, secret);
        const size_t slash = path.find_last_of('/');
        if (slash != std::string::npos) { mkdir(path.substr(0, slash).c_str(), 0700); }
        { std::ofstream out(path); out << to_hex(seed, 32) << "\n"; }
        chmod(path.c_str(), 0600);
        std::printf("Private key written to %s (keep it; back it up somewhere safe).\nPublic key: %s\n", path.c_str(), to_hex(pub, 32).c_str());
        for (size_t i = 0; i + 1 < args.size(); ++i)
        {
            if (args[i] == "--header")
            {
                std::ofstream out(args[i + 1]);
                out << "// The public key that updates must be signed with. Generated by: gss update-keygen\n#pragma once\n#define GSS_UPDATE_PUBLIC_KEY_HEX \"" << to_hex(pub, 32) << "\"\n";
                std::printf("Wrote %s. Rebuild the apps so they carry it.\n", args[i + 1].c_str());
            }
        }
        return 0;
    }

    // gss pack DIR OUT.gsu   - every file under DIR (with its permissions) into one update package
    int cmd_pack(App &app, const std::vector<std::string> &args)
    {
        if (args.size() < 2) { std::fprintf(stderr, "usage: gss pack DIR OUT.gsu\n"); return 2; }
        std::vector<FileEntry> entries;
        if (!app.files.list(args[0], entries) || entries.empty()) { std::fprintf(stderr, "Nothing to pack in %s\n", args[0].c_str()); return 1; }
        std::vector<PackFile> files;
        for (const FileEntry &e : entries)
        {
            PackFile f;
            f.path = e.path;
            struct stat st{};
            f.mode = stat((args[0] + "/" + e.path).c_str(), &st) == 0 ? (st.st_mode & 0777) : 0644;
            if (!app.files.read(args[0], e.path, f.data)) { std::fprintf(stderr, "Cannot read %s\n", e.path.c_str()); return 1; }
            files.push_back(std::move(f));
        }
        const std::string bytes = pack_update(app.codec, files);
        if (bytes.empty()) { std::fprintf(stderr, "Packing failed\n"); return 1; }
        std::ofstream out(args[1], std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        std::printf("packed %zu files, %zu bytes -> %s\n", files.size(), bytes.size(), args[1].c_str());
        return out ? 0 : 1;
    }

    std::unique_ptr<Cloud> update_cloud(App &app, const std::string &folder, std::string &error)
    {
        if (!folder.empty())
        {
            if (!app.files.make_dirs(folder)) { error = "Cannot use the folder " + folder; return nullptr; }
            return std::make_unique<FolderCloud>(app.files, folder);
        }
        return make_cloud(app, error);
    }

    // gss publish --version 1.2.3 [--notes TEXT] [--min-version 1.0.0] [--folder DIR] --pkg KEY=FILE.gsu ...
    int cmd_publish(App &app, const std::vector<std::string> &args)
    {
        Release release;
        std::map<std::string, std::string> packages;
        std::string folder;
        for (size_t i = 0; i < args.size(); ++i)
        {
            const std::string &a = args[i];
            if (i + 1 >= args.size()) { break; }
            if (a == "--version") { release.version = args[++i]; }
            else if (a == "--notes") { release.notes = args[++i]; }
            else if (a == "--min-version") { release.min_version = args[++i]; }
            else if (a == "--folder") { folder = args[++i]; }
            else if (a == "--pkg")
            {
                const std::string spec = args[++i];
                const size_t eq = spec.find('=');
                if (eq == std::string::npos) { std::fprintf(stderr, "--pkg wants KEY=FILE\n"); return 2; }
                packages[spec.substr(0, eq)] = app.read_text(spec.substr(eq + 1));
                if (packages[spec.substr(0, eq)].empty()) { std::fprintf(stderr, "Cannot read %s\n", spec.substr(eq + 1).c_str()); return 1; }
            }
        }
        if (release.version.empty() || packages.empty()) { std::fprintf(stderr, "usage: gss publish --version 1.2.3 [--notes TEXT] [--min-version V] [--folder DIR] --pkg KEY=FILE.gsu ...\n"); return 2; }
        release.published = app.clock.now();
        uint8_t secret[64];
        std::string error;
        if (!load_update_key(secret, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        auto cloud = update_cloud(app, folder, error);
        if (!cloud) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        if (!publish_release(*cloud, release, packages, secret, error)) { std::fprintf(stderr, "Publish failed: %s\n", error.c_str()); return 1; }
        std::printf("Published %s with %zu package(s).\n", release.version.c_str(), packages.size());
        return 0;
    }

    // gss update-check [--folder DIR] [--current 0.1.0]   - what an installed app would see
    int cmd_update_check(App &app, const std::vector<std::string> &args)
    {
        std::string folder, current = GSS_VERSION, error;
        for (size_t i = 0; i + 1 < args.size(); ++i) { if (args[i] == "--folder") { folder = args[i + 1]; } if (args[i] == "--current") { current = args[i + 1]; } }
        auto cloud = update_cloud(app, folder, error);
        if (!cloud) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        uint8_t pub[32];
        if (!built_in_update_key(pub)) { std::fprintf(stderr, "This build has no update key.\n"); return 1; }
        const UpdateCheck c = check_for_update(*cloud, pub, current);
        static const char *names[] = {"no update channel", "up to date", "update available", "INVALID", "error"};
        std::printf("%s", names[static_cast<int>(c.state)]);
        if (c.state == UpdateState::Available || c.state == UpdateState::UpToDate) { std::printf(": %s (minimum %s)%s", c.release.version.c_str(), c.release.min_version.c_str(), c.required ? ", this version must update" : ""); }
        if (!c.message.empty()) { std::printf(": %s", c.message.c_str()); }
        std::printf("\n");
        return c.state == UpdateState::Invalid || c.state == UpdateState::Error ? 1 : 0;
    }

    int cmd_login(App &app, const std::vector<std::string> &args)
    {
        for (size_t i = 0; i + 1 < args.size(); ++i)
        {
            if (args[i] == "--client") { app.config.set("client_file", args[i + 1]); app.save_config(); }
        }
        std::string error;
        auto drive = make_drive(app, false, error);
        if (!drive) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        DeviceCode code;
        if (!drive->begin_sign_in(code, error)) { std::fprintf(stderr, "Could not start sign-in: %s\n", error.c_str()); return 1; }
        std::printf("On your phone or computer, go to\n  %s\nand enter the code\n  %s\n\nWaiting for you to approve (Ctrl-C to cancel)...\n", code.url.c_str(), code.user_code.c_str());
        std::fflush(stdout);
        int wait = code.interval;
        for (int waited = 0; waited < code.expires_in; waited += wait)
        {
            app.clock.sleep(wait);
            switch (drive->poll_sign_in(code, error))
            {
                case SignInStatus::Done: std::printf("Signed in.\n"); return 0;
                case SignInStatus::SlowDown: wait += 5; break;
                case SignInStatus::Waiting: break;
                case SignInStatus::Expired: std::fprintf(stderr, "The code expired. Run gss login again.\n"); return 1;
                case SignInStatus::Denied: std::fprintf(stderr, "Access was denied.\n"); return 1;
                case SignInStatus::Error: std::fprintf(stderr, "Sign-in failed: %s\n", error.c_str()); return 1;
            }
        }
        std::fprintf(stderr, "The code expired. Run gss login again.\n");
        return 1;
    }

    int cmd_add(App &app, const std::vector<std::string> &args)
    {
        if (args.empty()) { std::fprintf(stderr, "usage: gss add <recipe.json> [--location ID] [--path FOLDER]\n"); return 2; }
        std::string locationId, path;
        for (size_t i = 1; i + 1 < args.size(); ++i)
        {
            if (args[i] == "--location") { locationId = args[i + 1]; }
            if (args[i] == "--path") { path = args[i + 1]; }
        }
        const std::string text = app.read_text(expand_home(args[0]));
        Recipe recipe;
        std::string error;
        if (!parse_recipe(text, recipe, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }

        const Location *location = nullptr;
        if (!locationId.empty()) { location = recipe.find_location(locationId); }
        else
        {
            const auto here = recipe.for_platform(app.platform);
            if (here.size() == 1) { location = here[0]; }
            else if (here.empty()) { std::fprintf(stderr, "This recipe has no location for '%s'. Use --location ID. Locations:\n", app.platform.c_str()); for (const Location &l : recipe.locations) { std::fprintf(stderr, "  %s (%s)\n", l.id.c_str(), l.platform.c_str()); } return 1; }
            else { std::fprintf(stderr, "Several locations fit this platform; pick one with --location ID:\n"); for (const Location *l : here) { std::fprintf(stderr, "  %s: %s\n", l->id.c_str(), l->app.c_str()); } return 1; }
        }
        if (!location) { std::fprintf(stderr, "No such location in the recipe.\n"); return 1; }

        // The save root: the user's choice, else the first suggestion that exists, else ask.
        std::string root = path.empty() ? std::string() : expand_home(path);
        if (root.empty())
        {
            for (const std::string &candidate : location->paths)
            {
                if (app.files.exists(expand_home(candidate))) { root = expand_home(candidate); std::printf("Found saves at %s\n", root.c_str()); break; }
            }
        }
        if (root.empty())
        {
            std::printf("None of the suggested folders exist here:\n");
            for (const std::string &candidate : location->paths) { std::printf("  %s\n", candidate.c_str()); }
            std::printf("Folder holding the saves (Enter to cancel): ");
            std::fflush(stdout);
            std::string answer;
            if (!std::getline(std::cin, answer) || answer.empty()) { std::printf("Cancelled.\n"); return 1; }
            root = expand_home(answer);
        }
        if (!app.files.exists(root)) { std::printf("Note: %s does not exist yet. The first sync will create it if the cloud has saves.\n", root.c_str()); }

        Snapshot preview;
        if (take_snapshot(app.files, root, location->include, location->exclude, preview, error))
        {
            std::printf("Preview: %zu files, %.1f KB in scope.\n", preview.files.size(), static_cast<double>(preview.total_bytes) / 1024.0);
            if (preview.total_bytes > 20ull * 1024 * 1024) { std::printf("warning: that is a lot of data for a save folder. Check the folder is right.\n"); }
        }
        const bool autoYes = std::find(args.begin(), args.end(), std::string("--yes")) != args.end();
        if (!autoYes && !confirm("Add " + recipe.name + " using " + root + "?", true)) { std::printf("Not added.\n"); return 1; }

        app.files.write(app.home, "recipes/" + recipe.id + ".json", text);
        Json entry = Json::object();
        entry.set("location", location->id).set("root", root);
        Json games = app.config.get("games").is_object() ? app.config.get("games") : Json::object();
        games.set(recipe.id, entry);
        app.config.set("games", games);
        app.save_config();
        std::printf("Added %s.\n", recipe.id.c_str());
        return 0;
    }

    int cmd_games(App &app, const std::vector<std::string> &args)
    {
        if (!args.empty() && args[0] == "--cloud")
        {
            std::string error;
            auto drive = make_cloud(app, error);
            if (!drive) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
            std::vector<CloudEntry> entries;
            if (drive->list("", entries) != Result::Ok) { std::printf("Nothing on the cloud yet.\n"); return 0; }
            for (const CloudEntry &e : entries) { if (e.is_dir) { std::printf("%s\n", e.name.c_str()); } }
            return 0;
        }
        if (!app.config.get("games").is_object() || app.config.get("games").members().empty()) { std::printf("No games added on this device. Use: gss add <recipe.json>\n"); return 0; }
        for (const auto &[id, entry] : app.config.get("games").members()) { std::printf("%s\n    %s (%s)\n", id.c_str(), entry.get("root").str().c_str(), entry.get("location").str().c_str()); }
        return 0;
    }

    int run_sync_command(App &app, const std::string &game, bool dryRun, bool yes, const std::string &prefer)
    {
        Known known;
        std::string error;
        if (!load_known(app, game, known, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        auto drive = make_cloud(app, error);
        if (!drive) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }

        Settings settings;
        settings.device = app.device();
        settings.keep   = app.keep();
        Sync sync(Adapters{&app.files, drive.get(), &app.ui, &app.clock, &app.codec}, app.home, settings);
        GameTarget target{&known.recipe, known.location, known.root};
        const DriveCloud *asDrive = dynamic_cast<DriveCloud *>(drive.get());

        Plan plan;
        if (!sync.plan(target, plan, error))
        {
            std::fprintf(stderr, "%s%s\n", error.c_str(), (asDrive && asDrive->needs_sign_in()) ? " (Run: gss login)" : (drive->last_error().empty() ? "" : (": " + drive->last_error()).c_str()));
            return 1;
        }
        std::printf("%s: %s\n", known.recipe.name.c_str(), plan.summary.c_str());
        if (dryRun || plan.action == Action::InSync || plan.action == Action::NothingHere) { return 0; }

        Resolution resolution = Resolution::Skip;
        if (plan.action == Action::Conflict)
        {
            std::printf("  this device: %zu files, changed %s\n", plan.local.files.size(), format_time(static_cast<double>(plan.local.newest_mtime)).c_str());
            std::printf("  the cloud:   %d files, changed %s, from %s\n", plan.latest.count, format_time(plan.latest.time).c_str(), plan.latest.device.c_str());
            std::printf("Either way, the save you do not pick is kept in the cloud and is never pruned.\n");
            std::string answer = prefer;
            if (answer.empty())
            {
                std::printf("Make [l]ocal (this device) or [c]loud the active save, or [s]kip? ");
                std::fflush(stdout);
                if (!std::getline(std::cin, answer)) { answer = "s"; std::printf("\n"); }
            }
            if (!answer.empty() && (answer[0] == 'l')) { resolution = Resolution::LocalActive; }
            else if (!answer.empty() && (answer[0] == 'c')) { resolution = Resolution::CloudActive; }
            else { std::printf("Skipped. Nothing changed. This game still needs your decision.\n"); return 3; }
        }
        else if (!yes && !confirm(plan.action == Action::Download ? "Replace the saves on this device (a backup is made first)?" : "Upload now?", true))
        {
            std::printf("Cancelled. Nothing changed.\n");
            return 0;
        }

        const Outcome outcome = sync.execute(target, plan, resolution);
        std::printf("%s\n", outcome.message.c_str());
        if (!outcome.ok && !drive->last_error().empty()) { std::fprintf(stderr, "(%s)\n", drive->last_error().c_str()); }
        return outcome.ok ? 0 : 1;
    }

    int cmd_versions(App &app, const std::vector<std::string> &args)
    {
        if (args.empty()) { std::fprintf(stderr, "usage: gss versions <game>\n"); return 2; }
        std::string error;
        auto drive = make_cloud(app, error);
        if (!drive) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        Settings settings;
        settings.device = app.device();
        Sync sync(Adapters{&app.files, drive.get(), &app.ui, &app.clock, &app.codec}, app.home, settings);
        std::vector<VersionInfo> versions;
        sync.versions(args[0], versions);
        if (versions.empty()) { std::printf("No versions in the cloud.\n"); return 0; }
        for (const VersionInfo &v : versions)
        {
            std::printf("%s  %s  %d files  %s%s%s\n", v.name.c_str(), format_time(v.time).c_str(), v.count, v.active ? "ACTIVE " : "", v.kept_reason.empty() ? "" : "kept: ", v.kept_reason.c_str());
        }
        return 0;
    }

    int cmd_restore(App &app, const std::vector<std::string> &args)
    {
        if (args.size() < 2) { std::fprintf(stderr, "usage: gss restore <game> <version>\n"); return 2; }
        Known known;
        std::string error;
        if (!load_known(app, args[0], known, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        auto drive = make_cloud(app, error);
        if (!drive) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        if (!confirm("Make " + args[1] + " the active save on every device? (A backup of this device's saves is made first.)", false)) { std::printf("Cancelled.\n"); return 0; }
        Settings settings;
        settings.device = app.device();
        settings.keep   = app.keep();
        Sync sync(Adapters{&app.files, drive.get(), &app.ui, &app.clock, &app.codec}, app.home, settings);
        GameTarget target{&known.recipe, known.location, known.root};
        const Outcome outcome = sync.restore(target, args[1]);
        std::printf("%s\n", outcome.message.c_str());
        return outcome.ok ? 0 : 1;
    }

    int cmd_config(App &app, const std::vector<std::string> &args)
    {
        if (args.size() == 2 && args[0] == "device") { app.config.set("device", args[1]); app.save_config(); }
        else if (args.size() == 2 && args[0] == "keep") { app.config.set("keep", std::atoi(args[1].c_str())); app.save_config(); }
        std::printf("device: %s\nkeep:   %d versions per device\nplatform: %s\n", app.device().c_str(), app.keep(), app.platform.c_str());
        return 0;
    }

    void usage()
    {
        std::printf(
            "gss - GameSaveSync (manual sync)\n\n"
            "  gss login [--client FILE]        sign in to Google Drive (one time; repeat if it expires)\n"
            "  gss add RECIPE.json [--location ID] [--path FOLDER] [--yes]   start syncing a game on this device\n"
            "  gss games [--cloud]              games on this device, or the folders on the cloud\n"
            "  gss status GAME                  what a sync would do, changing nothing\n"
            "  gss sync GAME [--yes] [--prefer local|cloud]\n  gss sync --all                   every game on this device, asking nothing; conflicts are skipped\n"
            "  gss versions GAME                every version in the cloud\n"
            "  gss restore GAME VERSION         make an old version the active save everywhere\n"
            "  gss config [device NAME | keep N]\n"
            "  gss update-keygen [--header FILE]   make the key that signs updates (once)\n"
            "  gss pack DIR OUT.gsu             pack a folder into an update package\n"
            "  gss publish --version V --pkg KEY=FILE.gsu ... [--folder DIR]   publish a signed release to your Drive\n"
            "  gss update-check [--folder DIR]  what an installed app would see\n\n"
            "State lives in ~/.gss (override with GSS_HOME). The cloud is Google Drive, or a plain folder\nwith GSS_CLOUD=folder:/path.\n");
    }
} // namespace

int main(int argc, char **argv)
{
    const char *homeEnv = std::getenv("GSS_HOME");
    App app(homeEnv ? homeEnv : expand_home("~/.gss"));
    app.load_config();
    if (const char *platformEnv = std::getenv("GSS_PLATFORM")) { app.platform = platformEnv; }

    // A static Linux build (Knulli and other handhelds) may not know where the system certificates are. Certificate
    // checking stays on; the app looks for a bundle in GSS_CA_BUNDLE, then a cacert.pem next to the program.
    {
        std::string bundle = std::getenv("GSS_CA_BUNDLE") ? std::getenv("GSS_CA_BUNDLE") : "";
        if (bundle.empty())
        {
            const std::string self = argv[0];
            const size_t slash     = self.find_last_of('/');
            const std::string next = (slash == std::string::npos ? std::string(".") : self.substr(0, slash)) + "/cacert.pem";
            if (app.files.exists(next)) { bundle = next; }
        }
        if (!bundle.empty()) { app.http.set_ca_bundle(bundle); }
    }

    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") { usage(); return args.empty() ? 2 : 0; }
    const std::string command = args[0];
    args.erase(args.begin());

    auto flag = [&](const char *name) { for (const std::string &a : args) { if (a == name) { return true; } } return false; };
    auto option = [&](const char *name) { for (size_t i = 0; i + 1 < args.size(); ++i) { if (args[i] == name) { return args[i + 1]; } } return std::string(); };
    app.clientFile = option("--client");

    if (command == "login") { return cmd_login(app, args); }
    if (command == "add") { return cmd_add(app, args); }
    if (command == "games") { return cmd_games(app, args); }
    if (command == "versions") { return cmd_versions(app, args); }
    if (command == "restore") { return cmd_restore(app, args); }
    if (command == "config") { return cmd_config(app, args); }
    if (command == "update-keygen") { return cmd_update_keygen(app, args); }
    if (command == "pack") { return cmd_pack(app, args); }
    if (command == "publish") { return cmd_publish(app, args); }
    if (command == "update-check") { return cmd_update_check(app, args); }
    if (command == "sync" && flag("--all"))
    {
        // For a handheld with no keyboard: sync every game added on this device. Anything that needs a decision
        // (a conflict) is skipped and reported, never guessed.
        if (!app.config.get("games").is_object() || app.config.get("games").members().empty()) { std::printf("No games added on this device.\n"); return 0; }
        int problems = 0, decisions = 0;
        for (const auto &[id, entry] : app.config.get("games").members())
        {
            std::printf("--- %s\n", id.c_str());
            std::fflush(stdout);
            const int code = run_sync_command(app, id, false, true, option("--prefer"));
            if (code == 3) { ++decisions; }
            else if (code != 0) { ++problems; }
        }
        if (problems == 0 && decisions == 0) { std::printf("\nAll games are done.\n"); return 0; }
        if (decisions) { std::printf("\n%d game(s) have a conflict that needs your decision. Run: gss sync GAME\n", decisions); }
        if (problems) { std::printf("\n%d game(s) had a problem (see above). Nothing was overwritten without a backup.\n", problems); }
        return 1;
    }
    if (command == "status" || command == "sync")
    {
        if (args.empty() || args[0].rfind("--", 0) == 0) { std::fprintf(stderr, "usage: gss %s GAME\n", command.c_str()); return 2; }
        return run_sync_command(app, args[0], command == "status", flag("--yes"), option("--prefer"));
    }
    usage();
    return 2;
}
