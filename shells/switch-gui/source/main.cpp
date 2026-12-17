// Switch shell: draws the shared interface into the framebuffer, maps the pad and touch screen to its input,
// reports charger state, and keeps the automatic sync running while the app is open.
#include "adapters.hpp"
#include "log.hpp"
#include "sslhttp.hpp"
#include "gssui/app.hpp"
#include "gss/recipe.hpp"
#include "zlibcodec.hpp"
#include "overlay_model.hpp"
#include "model.hpp"

#include <switch.h>

#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <new>
#include <cstdlib>
#include <ctime>

using namespace gssui;

namespace
{
    constexpr int W = 1280, H = 720;
    constexpr const char *DATA = "sdmc:/config/GameSaveSync";

    bool g_psm = false;

    PowerState read_power()
    {
        PowerState p;
        if (!g_psm) { return p; }
        PsmChargerType charger = PsmChargerType_Unconnected;
        u32 percent            = 100;
        if (R_SUCCEEDED(psmGetChargerType(&charger))) { p.on_battery = (charger == PsmChargerType_Unconnected); }
        if (R_SUCCEEDED(psmGetBatteryChargePercentage(&percent))) { p.low_power = p.on_battery && percent < 15; }
        return p;
    }

    struct Repeat
    {
        double next{0};
        bool held{false};
    };

    double now_seconds() { return static_cast<double>(armTicksToNs(armGetSystemTick())) / 1e9; }
} // namespace

// Everything the app owns lives inside this function, so it is all destroyed (the worker joined, the TLS connection closed,
// the sockets released) before main() shuts the services down. Closing a service while something still uses it is what
// made quitting crash on the Switch.
static std::string g_nroPath = "sdmc:/switch/GameSaveSync/GameSaveSync.nro";   // the running program, as the loader gave it
static bool g_restart = false;

static void run_app(PadState &pad)
{
    NWindow *win = nwindowGetDefault();
    Framebuffer fb;
    framebufferCreate(&fb, win, W, H, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);

    mkdir("sdmc:/config", 0777);
    mkdir(DATA, 0777);
    gssnx::log_init(std::string(DATA) + "/log-app.txt", "app");
    gssnx::log("---- app started: build %s %s, firmware %u.%u.%u", __DATE__, __TIME__, HOSVER_MAJOR(hosversionGet()), HOSVER_MINOR(hosversionGet()), HOSVER_MICRO(hosversionGet()));

    gssnx::SdFiles files;
    // The console's own TLS service keeps a TLS library out of our memory. If it does not work on some firmware, creating the file
    // sdmc:/config/GameSaveSync/use_curl switches to libcurl with the bundled certificates.
    gssnx::SslHttp sslHttp;
    gssnx::CurlHttp curlHttp;
    struct stat probeInfo{};
    const bool useCurl = !sslHttp.ready() || stat("sdmc:/config/GameSaveSync/use_curl", &probeInfo) == 0;
    gss::Http &http = useCurl ? static_cast<gss::Http &>(curlHttp) : static_cast<gss::Http &>(sslHttp);
    gssnx::log("http: %s", useCurl ? (sslHttp.ready() ? "libcurl (use_curl file present)" : "libcurl (the TLS service did not start)") : "the console TLS service");
    gssnx::ConsoleClock clock;
    gss::ZlibCodec codec;
    mkdir("sdmc:/config", 0777);
    mkdir(DATA, 0777);
    gssnx::SdSecrets secrets(std::string(DATA) + "/secrets.json");
    gssui::DriveService drive(http, secrets, clock, files, {std::string(DATA) + "/google_client.json", "sdmc:/config/SaveSync/client_secret.json"},
                                {std::string(DATA) + "/rclone.conf", "sdmc:/config/SaveSync/rclone.conf"});   // Carryover's Google login, if its rclone.conf is copied here

    Platform p;
    p.id               = "switch";
    p.list_users       = []() { std::vector<gssui::UserChoice> out; for (const gssnx::NxUser &u : gssnx::list_users()) { out.push_back({u.id, u.name}); } return out; };
    p.choose_user      = [](const std::string &id) { gssnx::set_preferred_user(id); };
    p.selftest         = []() -> std::vector<gssui::SelfCheck>
    {
        std::vector<gssui::SelfCheck> out;
        struct stat st{};
        const std::time_t now = std::time(nullptr);
        // The background job: installed, set to start at boot, and alive.
        out.push_back({"Background job is installed", stat("sdmc:/atmosphere/contents/4200000000475353/exefs.nsp", &st) == 0, "atmosphere/contents/4200000000475353"});
        out.push_back({"Background job starts at boot", stat("sdmc:/atmosphere/contents/4200000000475353/flags/boot2.flag", &st) == 0, "boot2.flag"});
        {
            const std::string alive = gssnx::read_text_file(std::string(DATA) + "/alive.txt");
            const double age = alive.empty() ? 1e9 : static_cast<double>(now) - std::atof(alive.c_str());
            const bool fresh = age >= 0 && age < 120;
            out.push_back({"Background job is running", fresh, fresh ? "heartbeat " + std::to_string(static_cast<int>(age)) + " s ago" : "no recent heartbeat: it starts after a console restart (and waits while this app is open)"});
        }
        {
            const std::string status = gssnx::read_text_file(std::string(DATA) + "/status.json");
            out.push_back({"Background job has written its status", !status.empty(), status.empty() ? "no status.json yet" : std::to_string(status.size()) + " bytes"});
        }
        // Ultrahand: its toast folder (the job writes a small file there when a save has been uploaded or updated), and the overlay.
        out.push_back({"Ultrahand notification folder exists", stat("sdmc:/config/ultrahand/notifications", &st) == 0, "toasts need Ultrahand with notifications switched on in its own settings"});
        out.push_back({"Overlay is installed", stat("sdmc:/switch/.overlays/GameSaveSync.ovl", &st) == 0, "switch/.overlays/GameSaveSync.ovl"});
        out.push_back({"Network is up", [] { bool up = false; u32 st2 = 0; if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) { NifmInternetConnectionStatus cs; if (R_SUCCEEDED(nifmGetInternetConnectionStatus(nullptr, nullptr, &cs))) { up = cs == NifmInternetConnectionStatus_Connected; } (void)st2; nifmExit(); } return up; }(), ""});
        return out;
    };
    p.background_line  = [&files]() -> std::string
    {
        // One plain line about the background job (the part that syncs while a game is being played). Read at most every 5 seconds.
        static std::string line;
        static std::time_t at = 0;
        const std::time_t now = std::time(nullptr);
        if (now - at >= 5 || line.empty())
        {
            at = now;
            const gssoverlay::View v = gssoverlay::make_view(gssnx::read_text_file(std::string(DATA) + "/status.json"), gssnx::read_text_file(std::string(DATA) + "/alive.txt"), static_cast<double>(now));
            const std::string summary = gssui::background_summary(gssnx::read_text_file(std::string(DATA) + "/status.json"), gssnx::read_text_file(std::string(DATA) + "/alive.txt"), static_cast<double>(now));
            line = v.job_running ? (summary.empty() ? "Background sync is running, so saves update while you play" : summary)
                                 : "Background sync is not running (it starts after the console restarts)";
        }
        return line;
    };
    p.update_key       = "switch-app";
    // The program (and its overlay) are replaced on the SD card; the new program runs after a restart. The background job is replaced only when
    // the user picks it: it is loaded at boot, so a bad one could stop the console starting, and the old file is kept as exefs.nsp.old.
    p.install_update   = [](const std::string &key, const std::vector<gss::PackFile> &packFiles, std::string &message, bool &restart)
    {
        int done = 0;
        for (const gss::PackFile &f : packFiles)
        {
            std::string target, error;
            if (key == "switch-job" && f.path == "exefs.nsp") { target = "sdmc:/atmosphere/contents/4200000000475353/exefs.nsp"; }
            else if (key == "switch-app" && f.path == "GameSaveSync.nro") { target = g_nroPath; }
            else if (key == "switch-app" && f.path == "GameSaveSync.ovl") { target = "sdmc:/switch/.overlays/GameSaveSync.ovl"; }
            else { continue; }
            if (!gssnx::replace_file(target, f.data, error)) { message = error; return false; }
            ++done;
        }
        if (!done) { message = "the package held nothing for this console"; return false; }
        restart = true;
        message = key == "switch-job" ? "The background job was replaced. It starts running the new version at the next restart of the console." : "The app was replaced.";
        return true;
    };
    // Restarting into the new version chains to the program's own file through the homebrew loader (envSetNextLoad). A loader that does not offer that (this app started
    // from a HOME-menu shortcut, say) cannot, so then the person is asked to start it again by hand, as the app already does where there is no restart.
    if (envHasNextLoad()) { p.restart_app = []() { g_restart = true; }; }
    // The background job (a system module) starts at boot only while its flag file exists; the app switches that file.
    p.background_enabled = []() { struct stat st{}; return stat("sdmc:/atmosphere/contents/4200000000475353/flags/boot2.flag", &st) == 0; };
    p.background_set     = [](bool on, std::string &message)
    {
        const char *flag = "sdmc:/atmosphere/contents/4200000000475353/flags/boot2.flag";
        if (!on) { std::remove(flag); message = "The background job will not start at the next restart of the console. Until then it keeps running."; return true; }
        FILE *nsp = std::fopen("sdmc:/atmosphere/contents/4200000000475353/exefs.nsp", "rb");
        if (!nsp) { message = "The background job is not installed on this SD card. Install it with the update (Settings > Updates) or copy the atmosphere folder from the download."; return false; }
        std::fclose(nsp);
        mkdir("sdmc:/atmosphere/contents/4200000000475353/flags", 0777);
        FILE *f = std::fopen(flag, "wb");
        if (!f) { message = "Could not write the start-up flag on the SD card."; return false; }
        std::fclose(f);
        message = "From the next restart of the console, saves sync in the background: when you leave a game, and while the console sits at the HOME menu. If the console ever fails to start, delete that flag file (boot2.flag) on the SD card.";
        return true;
    };
    p.background_help = "A small background program starts with the console and syncs your saves when you close a game, without opening this app. It takes effect at the next restart of the console.";
    p.role             = "app";   // the background job stays away while this app is open (see AutoSync)
    // Starting a game: the console starts the title when this app ends (libnx appletRequestLaunchApplication: allowed for an application, and for a library applet
    // on 5.0.0+). This app does not wait for it; the background job finishes the play session when the title closes (ui/src/play.hpp). Not tried on a console yet.
    // The games installed on this console, with the names the console shows: the console is asked for each one's control data (libnx ns). Only titles that have such data
    // and a name are listed. Runs on a worker thread; the control data is big (about 150 KiB), so it is on the heap and reused. Not tried on a console yet.
    p.list_titles      = [](std::vector<gssui::TitleInfo> &out, std::string &error)
    {
        const Result init = nsInitialize();
        if (R_FAILED(init))
        {
            char text[120];
            std::snprintf(text, sizeof(text), "The console's game list could not be opened (error 0x%x).", static_cast<unsigned>(init));
            error = text;
            return false;
        }
        std::vector<NsApplicationRecord> records;
        constexpr s32 PAGE = 256;
        for (s32 offset = 0;; offset += PAGE)
        {
            std::vector<NsApplicationRecord> page(PAGE);
            s32 count = 0;
            if (R_FAILED(nsListApplicationRecord(page.data(), PAGE, offset, &count)) || count <= 0) { break; }
            records.insert(records.end(), page.begin(), page.begin() + count);
            if (count < PAGE) { break; }
        }
        auto *control = new (std::nothrow) NsApplicationControlData;
        if (!control) { nsExit(); error = "Not enough memory to read the game list."; return false; }
        for (const NsApplicationRecord &record : records)
        {
            u64 actual = 0;
            if (R_FAILED(nsGetApplicationControlData(NsApplicationControlSource_Storage, record.application_id, control, sizeof(*control), &actual)) || actual < sizeof(NacpStruct)) { continue; }
            NacpLanguageEntry *entry = nullptr;
            if (R_FAILED(nacpGetLanguageEntry(&control->nacp, &entry)) || !entry || !entry->name[0]) { continue; }
            char id[24];
            std::snprintf(id, sizeof(id), "%016llX", static_cast<unsigned long long>(record.application_id));
            out.push_back({id, std::string(entry->name, strnlen(entry->name, sizeof(entry->name)))});
        }
        delete control;
        nsExit();
        if (out.empty()) { error = "The console did not list any games."; return false; }
        return true;
    };
    p.launch_detached  = true;
    p.launch_start     = [](const gss::LaunchSpec &spec, std::string &error)
    {
        // A homebrew program is started through its HOME-menu shortcut (a forwarder: an installed title of its own that runs one program), by that title's id, like a game.
        // Chain-loading a .nro from here is not supported: it needs the loader that started this app to allow it, and a forwarder gives exact start and end instead.
        if (spec.homebrew())
        {
            // A program file: the homebrew loader that started this app is asked to run it next (what the homebrew menu itself does), and this app ends. The console does not tell
            // us when that program closes, so the session is finished when the background program next sees the menu with no game running, or when this app is opened again.
            if (!envHasNextLoad()) { error = "This app was not started from the homebrew menu, so it cannot start another program. Start the program from there, or give the game a shortcut."; return false; }
            auto quoted = [](const std::string &text)
            {
                std::string out = "\"";
                for (const char c : text) { if (c == '"' || c == '\\') { out += '\\'; } out += c; }
                return out + "\"";
            };
            std::string argv = quoted(spec.exe);
            for (const std::string &arg : spec.args) { argv += " " + quoted(arg); }
            const Result next = envSetNextLoad(spec.exe.c_str(), argv.c_str());
            if (R_FAILED(next))
            {
                char text[120];
                std::snprintf(text, sizeof(text), "The console would not start the program (error 0x%x). Is the file still there?", static_cast<unsigned>(next));
                error = text;
                return false;
            }
            return true;
        }
        const std::string id = spec.switch_title();
        if (id.empty()) { error = "This game cannot be started from here: it has no Switch title."; return false; }
        const Result rc = appletRequestLaunchApplication(std::strtoull(id.c_str(), nullptr, 16), nullptr);
        if (R_FAILED(rc))
        {
            char text[120];
            std::snprintf(text, sizeof(text), "The console would not start the game (error 0x%x). Is it installed?", static_cast<unsigned>(rc));
            error = text;
            return false;
        }
        return true;
    };
    p.default_device   = "Switch";
    p.data_dir         = DATA;
    p.recipe_dirs      = {std::string(DATA) + "/recipes", "romfs:/recipes"};
    p.save_search_roots = {"sdmc:/switch"};   // a homebrew port keeps its data under its own folder here; the game database looks for a game's save folders in it
    p.browse_root      = "sdmc:/";
    p.browse_shortcuts = {"sdmc:/switch", "sdmc:/JKSV", "sdmc:/config", "sdmc:/"};
    p.controller_style = true;
    p.power            = read_power;
    p.on_log           = [](const std::string &line) { gssnx::log_text(line); };
    p.files            = &files;
    p.clock            = &clock;
    p.codec            = &codec;
    p.cloud            = &drive;
    p.http             = &http;      // cover pictures come from public sites (the same TLS the Drive login uses)

    // The background job has no romfs, so it reads recipes from the SD card: keep a copy there up to date.
    {
        mkdir((std::string(DATA) + "/recipes").c_str(), 0777);
        std::vector<gss::DirEntry> bundled;
        if (files.children("romfs:/recipes", bundled))
        {
            for (const gss::DirEntry &entry : bundled)
            {
                std::string text;
                if (entry.is_dir || !files.read("romfs:/recipes", entry.name, text)) { continue; }
                // A recipe that was updated over the network (higher revision) is not overwritten by the older one built into the app.
                gss::Recipe bundledRecipe, existing;
                std::string existingText, error;
                const bool haveBoth = gss::parse_recipe(text, bundledRecipe, error) && files.read(std::string(DATA) + "/recipes", entry.name, existingText) && gss::parse_recipe(existingText, existing, error);
                if (haveBoth && existing.revision > bundledRecipe.revision) { continue; }
                std::string already;
                if (files.read(std::string(DATA) + "/recipes", entry.name, already) && already == text) { continue; }   // the game database (a megabyte) is not rewritten at every start
                files.write(std::string(DATA) + "/recipes", entry.name, text);
            }
        }
    }

    App app(p);
    Canvas canvas(W, H);

    struct Map { u64 button; Key key; bool repeat; };
    const Map map[] = {
        {HidNpadButton_Up | HidNpadButton_StickLUp, Key::Up, true},
        {HidNpadButton_Down | HidNpadButton_StickLDown, Key::Down, true},
        {HidNpadButton_Left | HidNpadButton_StickLLeft, Key::Left, true},
        {HidNpadButton_Right | HidNpadButton_StickLRight, Key::Right, true},
        {HidNpadButton_A, Key::Accept, false},
        {HidNpadButton_B, Key::Back, false},
        {HidNpadButton_X, Key::Alt1, false},
        {HidNpadButton_Y, Key::Alt2, false},
        {HidNpadButton_Plus, Key::Menu, false},
        {HidNpadButton_L, Key::PageUp, true},
        {HidNpadButton_R, Key::PageDown, true},
    };
    Repeat repeats[sizeof(map) / sizeof(map[0])];
    bool touching = false;
    int lastX = 0, lastY = 0;
    double last = now_seconds();
    bool first  = true;

    while (appletMainLoop())
    {
        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad);
        const u64 held = padGetButtons(&pad);
        const double t = now_seconds();
        bool input     = false;
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i)
        {
            if (down & map[i].button)
            {
                app.handle(gssui::Event::press(map[i].key));
                repeats[i] = {t + 0.4, true};
                input      = true;
            }
            else if (map[i].repeat && (held & map[i].button) && repeats[i].held && t >= repeats[i].next)
            {
                app.handle(gssui::Event::press(map[i].key));
                repeats[i].next = t + 0.09;
                input           = true;
            }
            else if (!(held & map[i].button)) { repeats[i].held = false; }
        }

        HidTouchScreenState touch{};
        if (hidGetTouchScreenStates(&touch, 1) && touch.count > 0)
        {
            lastX = static_cast<int>(touch.touches[0].x);
            lastY = static_cast<int>(touch.touches[0].y);
            app.handle(touching ? gssui::Event::pointer_move(lastX, lastY) : gssui::Event::pointer_down(lastX, lastY));
            touching = true;
            input    = true;
        }
        else if (touching)
        {
            app.handle(gssui::Event::pointer_up(lastX, lastY));
            touching = false;
            input    = true;
        }

        app.update(static_cast<float>(t - last));
        last = t;
        if (app.wants_quit() || g_restart) { break; }

        if (first || app.needs_redraw() || input)
        {
            first = false;
            app.draw(canvas);
            u32 stride = 0;
            u32 *out   = static_cast<u32 *>(framebufferBegin(&fb, &stride));
            const uint32_t *src = canvas.pixels();
            for (int y = 0; y < H; ++y)
            {
                u32 *row = out + static_cast<size_t>(y) * (stride / 4);
                for (int x = 0; x < W; ++x)
                {
                    const uint32_t c = src[y * W + x];
                    row[x]           = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
                }
            }
            framebufferEnd(&fb);
        }
        else { svcSleepThread(app.busy() ? 16000000ULL : 33000000ULL); }
    }

    framebufferClose(&fb);
}

int main(int argc, char **argv)
{
    if (argc > 0 && argv && argv[0] && argv[0][0]) { g_nroPath = argv[0]; }
    romfsInit();
    socketInitializeDefault();
    g_psm = R_SUCCEEDED(psmInitialize());
    padConfigureInput(1, HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadHandheld);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    run_app(pad);

    gssnx::shutdown_save_data();   // unmount any save data and release the account service
    if (g_psm) { psmExit(); }
    socketExit();
    romfsExit();
    gssnx::log("app exited cleanly");
    if (g_restart) { envSetNextLoad(g_nroPath.c_str(), g_nroPath.c_str()); }   // the loader starts the (possibly new) program again
    return 0;
}
