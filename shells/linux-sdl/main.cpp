// Linux handheld shell (Knulli, muOS, ROCKNIX, Steam Deck, any desktop Linux; also runs on a Mac for testing).
// Everything device-specific is found at run time instead of being built in:
//   * the screen: whatever SDL2 gives (KMS/DRM, fbdev, X11, Wayland); the interface scales to its size
//   * the buttons: SDL's game controller database (PortMaster and the distro ship one for hundreds of devices), with
//     keyboard as a fallback; an optional device.json next to the app overrides the mapping
//   * power: /sys/class/power_supply, when it exists
// device.json (all keys optional): {"swap_ab": true, "name": "My handheld", "width": 720, "height": 480,
//   "scan_seconds": 30, "poll_seconds": 300}
#include "gssui/app.hpp"
#include "gamerun.hpp"
#include "model.hpp"
#include "../common/zlibcodec.hpp"
#include "../desktop/platform.hpp"
#include "gss/json.hpp"
#include "../common/overlay_model.hpp"

#include <SDL.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netdb.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace gssui;

namespace
{
    std::string read_file(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    std::string trim(std::string s)
    {
        while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r')) { s.pop_back(); }
        return s;
    }

    PowerState read_power()
    {
        PowerState p;
        DIR *dir = opendir("/sys/class/power_supply");
        if (!dir) { return p; }
        bool haveBattery = false, discharging = false;
        int capacity = 100;
        while (dirent *e = readdir(dir))
        {
            const std::string name = e->d_name;
            if (name == "." || name == "..") { continue; }
            const std::string base = "/sys/class/power_supply/" + name;
            if (trim(read_file(base + "/type")) != "Battery") { continue; }
            haveBattery = true;
            const std::string status = trim(read_file(base + "/status"));
            if (status == "Discharging") { discharging = true; }
            const std::string cap = trim(read_file(base + "/capacity"));
            if (!cap.empty()) { capacity = std::atoi(cap.c_str()); }
        }
        closedir(dir);
        if (haveBattery) { p.on_battery = discharging; p.low_power = discharging && capacity < 15; }
        return p;
    }

    // A process that is finished but not collected yet still shows in /proc; it is not running.
    bool is_zombie(const std::string &pid)
    {
        const std::string line = read_file("/proc/" + pid + "/stat");
        const size_t close = line.rfind(')');
        return close != std::string::npos && close + 2 < line.size() && line[close + 2] == 'Z';
    }

    // A name is the process's short name (comm), or "cmdline:<text>": any process whose command line contains the text. A port started through its launch script has a
    // process name nobody can know in advance, but its folder is in the command line of the script and of the game ("cmdline:.ports/insaniquarium/").
    bool process_running(const std::string &name)
    {
        const bool byCommandLine = name.compare(0, 8, "cmdline:") == 0;
        const std::string needle = byCommandLine ? name.substr(8) : std::string();
        if (byCommandLine && needle.empty()) { return false; }
        const std::string self = std::to_string(getpid());
        DIR *dir = opendir("/proc");
        if (!dir) { return false; }
        bool found = false;
        while (dirent *e = readdir(dir))
        {
            if (e->d_name[0] < '0' || e->d_name[0] > '9') { continue; }
            if (byCommandLine)
            {
                if (self == e->d_name) { continue; }
                std::string cmd = read_file(std::string("/proc/") + e->d_name + "/cmdline");
                for (char &c : cmd) { if (c == '\0') { c = ' '; } }
                if (cmd.find(needle) != std::string::npos && !is_zombie(e->d_name)) { found = true; break; }
            }
            else if (trim(read_file(std::string("/proc/") + e->d_name + "/comm")) == name.substr(0, 15)) { found = true; break; }
        }
        closedir(dir);
        return found;
    }

    // Asks the kernel not to suspend (Android-style wake locks, /sys/power/wake_lock) while a game's save is being uploaded. Not every kernel has it: then nothing happens, and an
    // upload cut short by sleep simply finishes after the wake (the session marker stays). Returns whether the kernel took the request.
    bool wake_lock(bool on)
    {
        const char *path = on ? "/sys/power/wake_lock" : "/sys/power/wake_unlock";
        const int fd = open(path, O_WRONLY);
        if (fd < 0) { return false; }
        const char name[] = "gamesavesync-upload";
        const bool ok = write(fd, name, sizeof(name) - 1) == static_cast<ssize_t>(sizeof(name) - 1);
        close(fd);
        return ok;
    }

    std::string env_or(const char *name, const std::string &fallback)
    {
        const char *v = std::getenv(name);
        return v && *v ? v : fallback;
    }

    struct Pad
    {
        SDL_GameController *controller{};
        SDL_Joystick *joystick{};
        SDL_JoystickID id{-1};
    };
} // namespace

// Handing the screen to a game and taking it back (see launch_start below). Set once the window exists; null in the daemon, which has no window.
static std::function<void()> g_closeDisplay, g_openDisplay;
static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }
static bool g_restartRequested = false;   // the app updated itself and starts the new program when it quits


// ---- background sync: the same engine with no window ---------------------------------------------------------------------------
// `gss-handheld --daemon` runs the sync app headless, keeping out of the window app's way (see AutoSync: roles "job" and "app").
// A boot service starts it; the window app can install or remove that service (Settings > Sync in the background).

static const char *SERVICE_DIR  = "/userdata/system/services";
static const char *SERVICE_NAME = "gamesavesync";

// NextUI (BaseOS, MinUI family) starts every script in $USERDATA_PATH/.hooks/boot.d at boot; that folder is on the SD card, so a
// system update or reflash does not remove it. Batocera-style systems (Knulli) use /userdata/system/services instead.
static std::string nextui_hook_path()
{
    const char *u = std::getenv("USERDATA_PATH");
    const std::string base = (u && *u) ? std::string(u) : std::string("/mnt/SDCARD/.userdata/h700");
    return base + "/.hooks/boot.d/gamesavesync.sh";
}
static bool nextui_system() { struct stat st{}; return stat("/mnt/SDCARD/.userdata", &st) == 0 || std::getenv("USERDATA_PATH") != nullptr; }

static bool service_installed()
{
    struct stat st{};
    if (nextui_system()) { return stat(nextui_hook_path().c_str(), &st) == 0; }
    return stat((std::string(SERVICE_DIR) + "/" + SERVICE_NAME).c_str(), &st) == 0;
}

static bool service_set(bool on, const std::string &appDir, const std::string &home, const std::string &platform, std::string &message)
{
    const bool nextui = nextui_system();
    const std::string path = nextui ? nextui_hook_path() : std::string(SERVICE_DIR) + "/" + SERVICE_NAME;
    if (!on)
    {
        if (nextui)
        {
            // Stop the running daemon, then remove the hook.
            if (std::system(("[ -f \"" + home + "/daemon.pid\" ] && kill \"$(cat \"" + home + "/daemon.pid\")\" 2>/dev/null").c_str()) != 0) { /* not running is fine */ }
        }
        else if (std::system((path + " stop >/dev/null 2>&1").c_str()) != 0) { /* not running is fine */ }
        std::remove(path.c_str());
        if (!nextui && std::system("command -v batocera-services >/dev/null 2>&1 && batocera-services disable gamesavesync >/dev/null 2>&1") != 0) { /* optional */ }
        message = "Background sync is off and will not start at boot.";
        return true;
    }
    struct stat st{};
    if (!nextui && stat("/userdata/system", &st) != 0) { message = "This does not look like a Knulli, Batocera or NextUI system, so there is no place to install a boot service."; return false; }
    char resolved[4096];
    const std::string dir = realpath(appDir.c_str(), resolved) ? std::string(resolved) : appDir;
    if (nextui)
    {
        std::string parent = path.substr(0, path.find_last_of('/'));
        std::system(("mkdir -p \"" + parent + "\"").c_str());
        std::ofstream out(path);
        out << "#!/bin/sh\n# GameSaveSync background sync. Installed by GameSaveSync (Settings > Sync in the background); delete this file to remove it.\n"
            << "APP=\"" << dir << "\"\nHOME_DIR=\"" << home << "\"\n"
            << "# NextUI runs this at boot. Start the daemon unless it is already running (it also guards itself with a lock).\n"
            << "cd \"$APP\" || exit 0\n"
            << "export LD_LIBRARY_PATH=\"${SDCARD_PATH:-/mnt/SDCARD}/.system/${PLATFORM:-h700}/lib:$LD_LIBRARY_PATH\"\n"
            << "GSS_HOME=\"$HOME_DIR\" GSS_PLATFORM=" << platform << " nohup ./gss-handheld --daemon </dev/null >/dev/null 2>&1 &\n"
            << "exit 0\n";
        out.close();
        if (!out) { message = "Could not write " + path; return false; }
        chmod(path.c_str(), 0755);
        std::system(("(" + path + ") >/dev/null 2>&1").c_str());   // start it now as well
        message = "Background sync is running now and will start at every boot.";
        return true;
    }
    mkdir(SERVICE_DIR, 0755);
    std::ofstream out(path);
    out << "#!/bin/bash\n# GameSaveSync background sync. Installed by GameSaveSync (Settings > Sync in the background); delete this file to remove it.\n"
        << "APP=\"" << dir << "\"\nHOME_DIR=\"" << home << "\"\n"
        << "case \"$1\" in\n"
        << "  start) cd \"$APP\" && GSS_HOME=\"$HOME_DIR\" GSS_PLATFORM=" << platform << " nohup ./gss-handheld --daemon >/dev/null 2>&1 & ;;\n"
        << "  stop) [ -f \"$HOME_DIR/daemon.pid\" ] && kill \"$(cat \"$HOME_DIR/daemon.pid\")\" 2>/dev/null ;;\n"
        << "  restart) \"$0\" stop; sleep 1; \"$0\" start ;;\n"
        << "  status) [ -f \"$HOME_DIR/daemon.pid\" ] && kill -0 \"$(cat \"$HOME_DIR/daemon.pid\")\" 2>/dev/null ;;\n"
        << "esac\nexit 0\n";
    out.close();
    if (!out) { message = "Could not write " + path; return false; }
    chmod(path.c_str(), 0755);
    const bool enabled = std::system("command -v batocera-services >/dev/null 2>&1 && batocera-services enable gamesavesync >/dev/null 2>&1") == 0;
    std::system((path + " restart >/dev/null 2>&1").c_str());   // start it now as well
    message = enabled ? "Background sync is running now and will start at every boot."
                      : "Background sync is running now. If it is not running after a restart, switch the service \"gamesavesync\" on in the system's Services settings.";
    return true;
}

static int run_daemon(Platform &p, const std::string &home, const std::string &self, char **argv)
{
    // One daemon at a time.
    const std::string lockPath = home + "/daemon.lock";
    const int lockFd = open(lockPath.c_str(), O_CREAT | O_RDWR, 0644);
    if (lockFd < 0 || flock(lockFd, LOCK_EX | LOCK_NB) != 0) { std::fprintf(stderr, "gss-handheld --daemon: already running\n"); return 0; }
    { std::ofstream pid(home + "/daemon.pid"); pid << getpid() << "\n"; }
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, nullptr); sigaction(SIGINT, &sa, nullptr); sigaction(SIGHUP, &sa, nullptr);
    p.on_status = [home](const std::string &json) { gssdesktop::PosixFiles f; f.write(home, "status.json", json); };
    p.role = "job";
    p.guard_crashes = true;
    p.uptime_seconds = []() { std::ifstream up("/proc/uptime"); double seconds = -1; up >> seconds; return seconds; };   // tells a restart of the device from a crash of this program when a sync marker is found
    // The daemon is the one that sees games start and end outside this app (NextUI starts them): it holds their saves, takes the cloud lock, and uploads the moment a game closes.
    p.watch_games = true;
    {
        auto log = p.on_log;
        p.keep_awake = [log](bool on)
        {
            const bool took = wake_lock(on);
            if (log) { log(std::string(on ? "keeping the device awake for the upload: " : "letting the device sleep again: ") + (took ? "the kernel took it" : "this kernel has no wake lock, so nothing changed")); }
        };
    }
    p.restart_app = []() { g_restartRequested = true; };
    {
        App app(p);
        gssdesktop::PosixFiles f;
        double lastAlive = -1000;
        auto now = []() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9; };
        double last = now();
        while (!g_stop && !g_restartRequested)
        {
            const double t = now();
            std::string request;
            if (f.read(home, "request.json", request)) { f.remove(home, "request.json"); app.request(request); }
            app.update(static_cast<float>(t - last));
            last = t;
            if (t - lastAlive > 30) { lastAlive = t; f.write(home, "alive.txt", std::to_string(static_cast<long long>(std::time(nullptr)))); }
            const double wait = app.busy() ? 0.2 : std::min(2.0, std::max(0.2, app.next_wake_seconds()));
            usleep(static_cast<useconds_t>(wait * 1e6));
        }
    }
    std::remove((home + "/daemon.pid").c_str());
    close(lockFd);
    if (g_restartRequested)
    {
        std::fflush(nullptr);
        execv(self.c_str(), argv);   // the updated program takes over
    }
    return 0;
}

// A readable name for a handheld that has none yet, from the system's host name ("rg34xxsp" -> "Anbernic RG34XX SP"), never a bare "Handheld":
// two handhelds (or a handheld and a phone) must be told apart in the conflict and "newest save" messages.
static std::string default_handheld_name()
{
    char buf[256] = {0};
    if (gethostname(buf, sizeof buf - 1) != 0 || !buf[0]) { return "Handheld"; }
    std::string host = buf, lower;
    for (char c : host) { lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
    if (lower.compare(0, 2, "rg") == 0)
    {
        std::string name = "Anbernic ";
        for (char c : lower) { name += static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }
        const size_t sp = name.size() >= 2 ? name.size() - 2 : std::string::npos;
        if (sp != std::string::npos && name.compare(sp, 2, "SP") == 0) { name.insert(sp, " "); }
        return name;
    }
    if (lower == "localhost" || lower == "linux" || lower == "batocera" || lower == "knulli") { return "Handheld"; }
    host[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(host[0])));
    return host;
}

// ---- a short message on the screen when a save has been uploaded or updated ----------------------------------------------------
// NextUI ships `show2.elf`, which draws a full-screen picture with a line of text for a few seconds. It is only used while NextUI itself is
// showing its menu (the process nextui.elf exists): while a game runs, nextui.elf is not running and the screen belongs to the game, so nothing is
// drawn then (the line still goes to the recent-activity list). device.json {"announce": false} turns it off.

static bool process_running(const char *name)
{
    DIR *proc = opendir("/proc");
    if (!proc) { return false; }
    bool found = false;
    while (dirent *e = readdir(proc))
    {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') { continue; }
        std::ifstream in(std::string("/proc/") + e->d_name + "/comm");
        std::string comm;
        if (in && std::getline(in, comm) && comm == name)
        {
            // A finished child that has not been collected yet still shows its name; it is not running.
            std::ifstream stat(std::string("/proc/") + e->d_name + "/stat");
            std::string line; std::getline(stat, line);
            const size_t close = line.rfind(')');
            if (close != std::string::npos && close + 2 < line.size() && line[close + 2] == 'Z') { continue; }
            found = true; break;
        }
    }
    closedir(proc);
    return found;
}

static void show_on_screen(const std::string &home, const std::string &text)
{
    const std::string tool = "/mnt/SDCARD/.system/h700/bin/show2.elf";
    struct stat st{};
    if (stat(tool.c_str(), &st) != 0 || !process_running("nextui.elf") || process_running("show2.elf")) { return; }
    // A 1x1 black picture: show2.elf wants an image path, the text is what matters.
    const std::string png = home + "/blank.png";
    if (stat(png.c_str(), &st) != 0)
    {
        static const unsigned char bytes[] = {0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x00,0x00,0x00,0x00,0x3a,0x7e,0x9b,0x55,0x00,0x00,0x00,0x0a,0x49,0x44,0x41,0x54,0x78,0x9c,0x63,0x60,0x00,0x00,0x00,0x02,0x00,0x01,0xe5,0x27,0xde,0xfc,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82};
        std::ofstream out(png, std::ios::binary); out.write(reinterpret_cast<const char *>(bytes), sizeof bytes);
    }
    // Double fork: the first child exits at once and is reaped here, so the tool (the grandchild) is adopted by init and never lingers as a zombie of
    // this long-running program (a zombie still has a name in /proc and would block every later message).
    const pid_t pid = fork();
    if (pid < 0) { return; }
    if (pid != 0) { int status = 0; waitpid(pid, &status, 0); return; }
    if (fork() != 0) { _exit(0); }
    setsid();
    const std::string lib = "/mnt/SDCARD/.system/h700/lib";
    setenv("LD_LIBRARY_PATH", lib.c_str(), 1);
    // show2.elf draws one unwrapped, centred line, so a long message would be cut off at both edges: shorten it to fit.
    const gssui::ScreenLine fitted = gssui::line_for_screen(text);
    const std::string image = "--image=" + png, message = "--text=" + fitted.text, size = "--fontsize=" + std::to_string(fitted.fontSize);
    execl(tool.c_str(), tool.c_str(), "--mode=simple", image.c_str(), message.c_str(), "--timeout=3", "--texty=45", size.c_str(), static_cast<char *>(nullptr));
    _exit(0);
}

int main(int argc, char **argv)
{
    // Where things live: next to the program by default (a handheld's Ports folder), or GSS_HOME.
    std::string self = argv[0];
    const size_t slash = self.find_last_of('/');
    const std::string appDir = slash == std::string::npos ? "." : self.substr(0, slash);
    const std::string home = env_or("GSS_HOME", appDir + "/data");

    static gssdesktop::PosixFiles files;
    static gssdesktop::CurlHttp http;
    static gssdesktop::SystemClock clock;
    static gss::ZlibCodec codec;
    files.make_dirs(home);
    static gssdesktop::FileSecrets secrets(home + "/secrets.json");
    for (const std::string &bundle : {appDir + "/cacert.pem", std::string("/etc/ssl/certs/ca-certificates.crt"), std::string("/etc/ssl/cert.pem")})
    {
        if (files.exists(bundle)) { http.set_ca_bundle(bundle); break; }
    }

    gss::Json device = gss::Json::object();
    {
        gss::Json parsed;
        if (gss::Json::parse(read_file(home + "/device.json"), parsed) && parsed.is_object()) { device = parsed; }
    }

    static gssui::FolderService folderCloud(files, env_or("GSS_CLOUD_FOLDER", ""));   // for tests: a plain folder instead of Drive
    static gssui::DriveService drive(http, secrets, clock, files, {home + "/google_client.json", appDir + "/google_client.json", env_or("GSS_CLIENT_FILE", "")},
                                     {home + "/rclone.conf", appDir + "/rclone.conf", env_or("GSS_RCLONE_CONF", "")});   // Carryover's Google login, if its rclone.conf is copied here

    Platform p;
#ifdef __APPLE__
    p.id = "mac";
#else
    p.id = env_or("GSS_PLATFORM", "knulli");
#endif
    p.data_dir = home;
    p.recipe_dirs = {home + "/recipes", appDir + "/recipes"};
    p.home_dir = env_or("HOME", "");
    // Where ports (PortMaster) keep their own data on the systems we know: the game database looks for a game's save folders inside them.
    p.save_search_roots = {"/mnt/SDCARD/Roms/Ports (PORTS)/.ports", "/mnt/SDCARD/Roms/PORTS/.ports", "/userdata/roms/ports", "/roms/ports", "/roms2/ports"};
    // The frontend's own way of keeping games, for the Add screen's three doors (see ui/src/screens_add.cpp). A desktop keeps its recipes list instead.
    if (p.id != "mac")
    {
        p.port_script_dirs = {"/mnt/SDCARD/Roms/Ports (PORTS)", "/mnt/SDCARD/Roms/PORTS", "/userdata/roms/ports", "/roms/ports", "/roms2/ports"};
        if (p.id == "baseos")
        {
            p.port_launcher            = "/mnt/SDCARD/Emus/h700/PORTS.pak/launch.sh";
            p.emulator_launcher_dirs   = {"/mnt/SDCARD/Emus/h700", "/mnt/SDCARD/.system/h700/paks/Emus"};
            p.rom_saves_dir            = "/mnt/SDCARD/Saves";
            p.emulator_prefix          = "NextUI";
        }
    }
    p.browse_root = env_or("HOME", "/");
    // the places the folder and file pickers jump to (only those that exist on this device are shown)
    p.browse_shortcuts = {"/mnt/SDCARD/Roms", "/mnt/SDCARD/Saves", "/mnt/SDCARD/Roms/Ports (PORTS)/.ports", "/userdata", "/userdata/saves", "/roms", "/mnt", env_or("HOME", "/") + "/.config"};
    p.controller_style = true;
    p.menu_button      = "Start";
    p.default_device = device.get("name").str().empty() ? default_handheld_name() : device.get("name").str();
    p.power = read_power;
    {
        // The system's own menu (frontend). Handhelds start a game by ending the menu and bring it back when the game ends, so "the menu process exists
        // again" means a game has just closed. device.json {"frontend": "name"} overrides the guess for this system.
        std::string frontend = device.get("frontend").str();
        if (frontend.empty())
        {
            frontend = p.id == "baseos" ? "nextui.elf" : p.id == "muos" ? "muxfrontend" : (p.id == "knulli" || p.id == "batocera") ? "emulationstation" : "";
        }
        if (!frontend.empty()) { p.frontend_visible = [frontend]() { return process_running(frontend.substr(0, 15).c_str()); }; }   // a process name (comm) is at most 15 characters
    }
    // Starting games from the app. The game gets the screen: the window is closed (a game that draws through KMS/DRM or the framebuffer cannot while this program holds
    // it) and opened again when the game is over. The runner (gamerun.hpp) starts the program in a session of its own and says when it has ended.
    static gssdesktop::GameRunner runner([](const std::string &name) { return process_running(name); });
    p.launch_start = [home](const gss::LaunchSpec &spec, std::string &error)
    {
        if (!gssdesktop::GameRunner::check(spec, error)) { return false; }
        if (g_closeDisplay) { g_closeDisplay(); }
        if (runner.start(spec, home + "/game.log", error)) { return true; }
        if (g_openDisplay) { g_openDisplay(); }   // it did not start: the app is still wanted on the screen
        return false;
    };
    p.launch_running = []() { return runner.running(); };
    p.launch_ended   = []() { if (g_openDisplay) { g_openDisplay(); } };
    p.any_running = [](const std::vector<std::string> &names) { for (const auto &n : names) { if (process_running(n)) { return true; } } return false; };
    if (device.get("scan_seconds").num(0) > 0) { p.scan_seconds_ac = p.scan_seconds_battery = static_cast<int>(device.get("scan_seconds").num()); }
    if (device.get("poll_seconds").num(0) > 0) { p.poll_seconds_ac = p.poll_seconds_battery = static_cast<int>(device.get("poll_seconds").num()); }
    p.on_log = [home](const std::string &line) { gssdesktop::append_log(home + "/log.txt", "handheld", line); };
#ifndef __APPLE__
#ifdef __aarch64__
    p.update_key = "handheld-arm64";
#else
    p.update_key = "linux-x86_64";
#endif
    // The program folder is replaced file by file (the program last); the new version starts when the app is restarted.
    p.install_update = [appDir](const std::string &, const std::vector<gss::PackFile> &packFiles, std::string &message, bool &restart)
    {
        restart = true;
        return gssdesktop::install_files(appDir, packFiles, "gss-handheld", message);
    };
    p.restart_app = []() { g_restartRequested = true; };
#endif
    if (const char *delay = std::getenv("GSS_UPDATE_DELAY")) { p.update_first_check_seconds = std::atoi(delay); }
    p.files = &files;
    p.clock = &clock;
    p.codec = &codec;
    p.cloud = std::getenv("GSS_CLOUD_FOLDER") ? static_cast<gssui::CloudService *>(&folderCloud) : static_cast<gssui::CloudService *>(&drive);
    p.http  = std::getenv("GSS_CLOUD_FOLDER") ? nullptr : &http;   // cover pictures come from public sites (a folder cloud, as in tests, has no network)
    // Nintendo-layout handhelds (BaseOS + NextUI on the H700) report the physical A as SDL "B": swap by default there; device.json overrides.
    const bool swapAB = device.get("swap_ab").boolean(p.id == "baseos");

    p.announce = [home, enabled = device.get("announce").boolean(true)](const std::string &line) { if (enabled) { show_on_screen(home, line); } };
    for (int i = 1; i + 1 < argc; ++i) { if (std::strcmp(argv[i], "--announce") == 0) { show_on_screen(home, argv[i + 1]); usleep(200000); return 0; } }

    bool daemon = false;
    for (int i = 1; i < argc; ++i) { if (std::strcmp(argv[i], "--daemon") == 0) { daemon = true; } }
    if (daemon) { return run_daemon(p, home, self, argv); }

    // The window app and the daemon keep out of each other's way, and the window app can switch the daemon on and off.
    p.role = "app";
    // Updates ask first on a handheld, as on the Switch: nobody wants a program replaced while they are about to play (Settings > Updates installs one).
    p.background_enabled = []() { return service_installed(); };
    p.background_line = [home]() -> std::string
    {
        // Is the background sync really running, and when did it last look? From the files the daemon keeps (alive.txt, status.json).
        static std::string line;
        static double at = 0;
        const double now = static_cast<double>(std::time(nullptr));
        if (now - at >= 5)   // an empty line (the program is not running) is cached too
        {
            at = now;
            gssdesktop::PosixFiles f;
            std::string alive, status;
            f.read(home, "alive.txt", alive);
            f.read(home, "status.json", status);
            line = gssui::background_summary(status, alive, now);
        }
        return line;
    };
    p.selftest = [home, appDir]() -> std::vector<gssui::SelfCheck>
    {
        std::vector<gssui::SelfCheck> out;
        struct stat st{};
        // The system's menu process, which brings the "back at the menu" check (it is not running while this app is open: the menu ends when an app starts).
        {
            std::string frontend = nextui_system() ? "nextui.elf" : "";
            out.push_back({"A menu process is known for the \"back at the menu\" check", !frontend.empty(), frontend.empty() ? "none known for this system: device.json {\"frontend\": \"name\"}" : frontend});
        }
        out.push_back({"On-screen message tool is present", stat("/mnt/SDCARD/.system/h700/bin/show2.elf", &st) == 0, "show2.elf (NextUI)"});
        out.push_back({"Background sync is installed to start at boot", service_installed(), service_installed() ? "boot hook present" : "turn on Settings > Sync in the background"});
        {
            std::ifstream alive(home + "/alive.txt");
            std::string line; std::getline(alive, line);
            const double age = static_cast<double>(std::time(nullptr)) - std::atof(line.c_str());
            const bool fresh = !line.empty() && age >= 0 && age < 120;
            out.push_back({"Background sync program is running", fresh, fresh ? "heartbeat " + std::to_string(static_cast<int>(age)) + " s ago" : "no recent heartbeat (starts at boot, or turn the setting off and on)"});
        }
        {
            // Wi-Fi: can this device look up Google's address?
            const double t0 = static_cast<double>(std::time(nullptr));
            addrinfo hints{}; hints.ai_socktype = SOCK_STREAM;
            addrinfo *res = nullptr;
            const int rc = getaddrinfo("www.googleapis.com", "443", &hints, &res);
            if (res) { freeaddrinfo(res); }
            out.push_back({"Wi-Fi works (looks up www.googleapis.com)", rc == 0, rc == 0 ? std::to_string(static_cast<int>(static_cast<double>(std::time(nullptr)) - t0)) + " s" : gai_strerror(rc)});
        }
        {
            // How slow is the SD card for a small write that must reach the card? (Slow cards make saves linger.)
            timespec a{}, b{};
            clock_gettime(CLOCK_MONOTONIC, &a);
            const std::string path = home + "/selftest-speed.tmp";
            const int fd = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
            bool ok = fd >= 0;
            if (ok) { const std::string block(65536, 'x'); ok = write(fd, block.data(), block.size()) == static_cast<ssize_t>(block.size()) && fsync(fd) == 0; close(fd); unlink(path.c_str()); }
            clock_gettime(CLOCK_MONOTONIC, &b);
            const double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
            out.push_back({"SD card takes a 64 KiB write quickly", ok && ms < 2000, ok ? std::to_string(static_cast<int>(ms)) + " ms" : "could not write"});
        }
        {
            // The kernel problems seen on this device: did this boot log any?
            std::ifstream kmsg("/proc/version");
            std::string v; std::getline(kmsg, v);
            out.push_back({"Kernel", true, v.substr(0, 60)});
        }
        return out;
    };
    p.background_set = [appDir, home, platform = p.id](bool on, std::string &message) { return service_set(on, appDir, home, platform, message); };
    p.background_help = "A small background program starts with the handheld and keeps your saves in step, even while a game is running (it waits for the game to close before replacing a save). Works on Knulli, Batocera and NextUI (BaseOS) systems.";

    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--selftest") == 0)
        {
            // Headless: run the self-check and print it (over adb or a terminal): gss-handheld --selftest
            gssui::App app(p);
            app.request("{\"cmd\":\"selftest\"}");
            std::string text;
            gssdesktop::PosixFiles f;
            if (f.read(home, "selftest.txt", text)) { std::fputs(text.c_str(), stdout); }
            return 0;
        }
    }
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   // buttons keep working when the window has no focus (a launcher or a headless test)
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0)
    {
        std::fprintf(stderr, "SDL could not start: %s\n", SDL_GetError());
        return 1;
    }
    if (const char *db = std::getenv("SDL_GAMECONTROLLERCONFIG_FILE")) { SDL_GameControllerAddMappingsFromFile(db); }
    for (const std::string &db : {home + "/gamecontrollerdb.txt", appDir + "/gamecontrollerdb.txt", std::string("/usr/share/sdl2-gamecontroller/gamecontrollerdb.txt"), std::string("/userdata/system/gamecontrollerdb.txt")})
    {
        if (files.exists(db)) { SDL_GameControllerAddMappingsFromFile(db.c_str()); }
    }

    int startupFramesAfterOpen = 0;
    const bool windowed = std::getenv("GSS_WINDOWED") != nullptr;
    int width = static_cast<int>(device.get("width").num(0)), height = static_cast<int>(device.get("height").num(0));
    Uint32 flags = SDL_WINDOW_SHOWN | (windowed ? SDL_WINDOW_RESIZABLE : SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (windowed && width <= 0) { width = 1100; height = 700; }
    SDL_Window *window = SDL_CreateWindow("GameSaveSync", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width > 0 ? width : 640, height > 0 ? height : 480, flags);
    if (!window) { std::fprintf(stderr, "No window: %s\n", SDL_GetError()); return 1; }
    SDL_Renderer *renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer) { renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE); }
    if (!renderer) { std::fprintf(stderr, "No renderer: %s\n", SDL_GetError()); return 1; }
    SDL_ShowCursor(windowed ? SDL_ENABLE : SDL_DISABLE);

    App app(p);
    std::unique_ptr<Canvas> canvas;
    SDL_Texture *texture = nullptr;
    int cw = 0, ch = 0;
    // The screen belongs to a game while one runs: everything of ours that holds it is let go, and made again afterwards.
    g_closeDisplay = [&]()
    {
        if (!window) { return; }
        if (texture) { SDL_DestroyTexture(texture); texture = nullptr; }
        if (renderer) { SDL_DestroyRenderer(renderer); renderer = nullptr; }
        SDL_DestroyWindow(window); window = nullptr;
        canvas.reset(); cw = ch = 0;
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    };
    g_openDisplay = [&]()
    {
        if (window) { return; }
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) { std::fprintf(stderr, "SDL could not start the screen again: %s\n", SDL_GetError()); return; }
        window = SDL_CreateWindow("GameSaveSync", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width > 0 ? width : 640, height > 0 ? height : 480, flags);
        if (window) { renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED); if (!renderer) { renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE); } }
        if (window) { SDL_ShowCursor(windowed ? SDL_ENABLE : SDL_DISABLE); }
        startupFramesAfterOpen = 12;
    };
    std::vector<Pad> pads;
    auto open_pad = [&](int index)
    {
        Pad pad;
        if (SDL_IsGameController(index)) { pad.controller = SDL_GameControllerOpen(index); }
        if (!pad.controller) { pad.joystick = SDL_JoystickOpen(index); }
        if (!pad.controller && !pad.joystick) { return; }
        pad.id = SDL_JoystickInstanceID(pad.controller ? SDL_GameControllerGetJoystick(pad.controller) : pad.joystick);
        pads.push_back(pad);
    };
    for (int i = 0; i < SDL_NumJoysticks(); ++i) { open_pad(i); }

    auto press = [&](Key k) { app.handle(gssui::Event::press(k)); };

    // GSS_VIRTUAL_PAD=1 (tests only): a virtual game controller, so the script can press real controller buttons through the same
    // code path a handheld's buttons take (SDL game controller events, the A/B swap, the d-pad).
    SDL_Joystick *virtualPad = nullptr;
    int virtualHeld = -1;
    if (std::getenv("GSS_VIRTUAL_PAD"))
    {
        const int index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15, 0);
        if (index >= 0) { virtualPad = SDL_JoystickOpen(index); }
        std::fprintf(stderr, "virtual pad: index %d, %s\n", index, index >= 0 ? "attached" : SDL_GetError());
    }

    // GSS_AUTOTEST=<script>: drives the app without a person, for tests in a container. One command per line:
    //   wait <seconds>   idle <most seconds>   key <up|down|left|right|accept|back|alt1|alt2|menu|pageup|pagedown>   shot <file.bmp>   quit
    // (idle: until the app has had nothing to do for 2 s, a second at least after the step before, at most that many seconds)
    struct Step { std::string cmd, arg; };
    std::vector<Step> script;
    size_t scriptPos = 0;
    double scriptWaitUntil = 0;
    bool idleWaiting = false;
    double idleSince = 0, idleStart = 0, idleGiveUp = 0;
    if (const char *path = std::getenv("GSS_AUTOTEST"))
    {
        std::istringstream lines(read_file(path));
        std::string line;
        while (std::getline(lines, line))
        {
            const size_t sp = line.find(' ');
            if (line.empty() || line[0] == '#') { continue; }
            script.push_back({line.substr(0, sp), sp == std::string::npos ? "" : line.substr(sp + 1)});
        }
    }
    auto now_s = []() { return static_cast<double>(SDL_GetTicks()) / 1000.0; };
    auto run_script = [&]() -> bool
    {
        if (virtualPad && virtualHeld >= 0) { SDL_JoystickSetVirtualButton(virtualPad, virtualHeld, 0); virtualHeld = -1; }   // let go on the frame after the press
        if (idleWaiting)
        {
            const double t = now_s();
            if (t - idleStart >= 1.0 && app.quiet() && !app.busy()) { if (idleSince == 0) { idleSince = t; } }
            else { idleSince = 0; }
            if ((idleSince > 0 && t - idleSince >= 2.0) || t >= idleGiveUp) { idleWaiting = false; }
            else { return true; }
        }
        while (scriptPos < script.size() && now_s() >= scriptWaitUntil)
        {
            const Step &s = script[scriptPos++];
            if (s.cmd == "pad" && virtualPad)
            {
                static const std::pair<const char *, int> buttons[] = {{"a", 0}, {"b", 1}, {"x", 2}, {"y", 3}, {"start", 6}, {"lb", 9}, {"rb", 10}, {"up", 11}, {"down", 12}, {"left", 13}, {"right", 14}};
                for (const auto &b : buttons) { if (s.arg == b.first) { SDL_JoystickSetVirtualButton(virtualPad, b.second, 1); virtualHeld = b.second; } }
                scriptWaitUntil = now_s() + 0.25;   // the press is seen, released, and the screen settles before the next step
                break;
            }
            if (s.cmd == "depth")
            {
                if (FILE *f = std::fopen(s.arg.c_str(), "w")) { std::fprintf(f, "%d\n", app.screen_depth()); std::fclose(f); }
                continue;
            }
            if (s.cmd == "wait") { scriptWaitUntil = now_s() + std::atof(s.arg.c_str()); }
            else if (s.cmd == "idle") { idleWaiting = true; idleSince = 0; idleStart = now_s(); idleGiveUp = idleStart + std::atof(s.arg.c_str()); break; }
            else if (s.cmd == "key")
            {
                static const std::pair<const char *, Key> names[] = {{"up", Key::Up}, {"down", Key::Down}, {"left", Key::Left}, {"right", Key::Right}, {"accept", Key::Accept}, {"back", Key::Back},
                                                                    {"alt1", Key::Alt1}, {"alt2", Key::Alt2}, {"menu", Key::Menu}, {"pageup", Key::PageUp}, {"pagedown", Key::PageDown}};
                for (const auto &n : names) { if (s.arg == n.first) { press(n.second); } }
            }
            else if (s.cmd == "shot" && canvas)
            {
                app.draw(*canvas);
                SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom(canvas->pixels(), canvas->width(), canvas->height(), 32, canvas->width() * 4, SDL_PIXELFORMAT_ARGB8888);
                if (surface) { SDL_SaveBMP(surface, s.arg.c_str()); SDL_FreeSurface(surface); }
            }
            else if (s.cmd == "bg" && p.background_set)
            {
                std::string message;
                const bool ok = p.background_set(s.arg == "on", message);
                if (FILE *f = std::fopen((home + "/bg-result.txt").c_str(), "w")) { std::fprintf(f, "%d %s\n", ok ? 1 : 0, message.c_str()); std::fclose(f); }
            }
            else if (s.cmd == "restart") { g_restartRequested = true; return false; }
            else if (s.cmd == "quit") { return false; }
        }
        return true;
    };
    const bool scripted = !script.empty();
    bool running = true;
    Uint32 last = SDL_GetTicks();
    bool redraw = true;
    int startupFrames = 12;   // a page-flipped display can show the other (empty) buffer after the first frame: present the first ones again
    while (running)
    {
        SDL_Event ev;
        // Sleep until something happens or the app next wants attention, so an idle handheld barely uses power.
        double wait = (app.busy() || app.needs_redraw() || scripted || startupFrames > 0) ? 0.033 : std::min(30.0, std::max(0.05, app.next_wake_seconds()));
        bool got = SDL_WaitEventTimeout(&ev, static_cast<int>(wait * 1000));
        while (got)
        {
            switch (ev.type)
            {
                case SDL_QUIT: running = false; break;
                case SDL_WINDOWEVENT: redraw = true; break;
                case SDL_CONTROLLERDEVICEADDED: case SDL_JOYDEVICEADDED: open_pad(ev.type == SDL_CONTROLLERDEVICEADDED ? ev.cdevice.which : ev.jdevice.which); break;
                case SDL_CONTROLLERBUTTONDOWN:
                {
                    Key k = Key::None;
                    switch (ev.cbutton.button)
                    {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP: k = Key::Up; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: k = Key::Down; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: k = Key::Left; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: k = Key::Right; break;
                        case SDL_CONTROLLER_BUTTON_A: k = swapAB ? Key::Back : Key::Accept; break;
                        case SDL_CONTROLLER_BUTTON_B: k = swapAB ? Key::Accept : Key::Back; break;
                        case SDL_CONTROLLER_BUTTON_X: k = Key::Alt1; break;
                        case SDL_CONTROLLER_BUTTON_Y: k = Key::Alt2; break;
                        case SDL_CONTROLLER_BUTTON_START: k = Key::Menu; break;
                        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: k = Key::PageUp; break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: k = Key::PageDown; break;
                        default: break;
                    }
                    if (k != Key::None) { press(k); }
                    break;
                }
                case SDL_CONTROLLERAXISMOTION:
                {
                    // The left stick acts as a d-pad: one step per push past 60%.
                    static int held[2] = {0, 0};
                    if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
                    {
                        const int i = ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX ? 0 : 1;
                        const int dir = ev.caxis.value > 20000 ? 1 : (ev.caxis.value < -20000 ? -1 : 0);
                        if (dir != 0 && dir != held[i]) { press(i == 0 ? (dir > 0 ? Key::Right : Key::Left) : (dir > 0 ? Key::Down : Key::Up)); }
                        held[i] = dir;
                    }
                    break;
                }
                case SDL_JOYBUTTONDOWN:
                {
                    // A pad SDL has no mapping for: common order on handhelds is A, B, X, Y, L, R, Select, Start.
                    bool mapped = false;
                    for (const Pad &pad : pads) { if (pad.id == ev.jbutton.which && pad.controller) { mapped = true; } }
                    if (mapped) { break; }
                    static const Key order[] = {Key::Accept, Key::Back, Key::Alt1, Key::Alt2, Key::PageUp, Key::PageDown, Key::None, Key::Menu};
                    if (ev.jbutton.button < 8 && order[ev.jbutton.button] != Key::None)
                    {
                        Key k = order[ev.jbutton.button];
                        if (swapAB && k == Key::Accept) { k = Key::Back; } else if (swapAB && k == Key::Back) { k = Key::Accept; }
                        press(k);
                    }
                    break;
                }
                case SDL_JOYHATMOTION:
                {
                    // A pad SDL maps as a game controller already reports its d-pad as controller buttons; counting the raw hat as well
                    // would move two rows per press.
                    bool mapped = false;
                    for (const Pad &pad : pads) { if (pad.id == ev.jhat.which && pad.controller) { mapped = true; } }
                    if (mapped) { break; }
                    if (ev.jhat.value & SDL_HAT_UP) { press(Key::Up); }
                    if (ev.jhat.value & SDL_HAT_DOWN) { press(Key::Down); }
                    if (ev.jhat.value & SDL_HAT_LEFT) { press(Key::Left); }
                    if (ev.jhat.value & SDL_HAT_RIGHT) { press(Key::Right); }
                    break;
                }
                case SDL_KEYDOWN:
                {
                    Key k = Key::None;
                    switch (ev.key.keysym.sym)
                    {
                        case SDLK_UP: k = Key::Up; break;
                        case SDLK_DOWN: k = Key::Down; break;
                        case SDLK_LEFT: k = Key::Left; break;
                        case SDLK_RIGHT: k = Key::Right; break;
                        case SDLK_RETURN: case SDLK_KP_ENTER: k = Key::Accept; break;
                        case SDLK_ESCAPE: k = Key::Back; break;
                        case SDLK_TAB: k = Key::Menu; break;
                        case SDLK_PAGEUP: k = Key::PageUp; break;
                        case SDLK_PAGEDOWN: k = Key::PageDown; break;
                        case SDLK_BACKSPACE: k = Key::Backspace; break;
                        case SDLK_x: k = Key::Alt1; break;
                        case SDLK_y: k = Key::Alt2; break;
                        default: break;
                    }
                    if (k != Key::None) { press(k); }
                    break;
                }
                case SDL_TEXTINPUT:
                {
                    const std::string text = ev.text.text;
                    size_t i = 0;
                    while (i < text.size()) { app.handle(gssui::Event::text(next_codepoint(text, i))); }
                    break;
                }
                case SDL_MOUSEBUTTONDOWN: app.handle(gssui::Event::pointer_down(ev.button.x, ev.button.y)); break;
                case SDL_MOUSEBUTTONUP: app.handle(gssui::Event::pointer_up(ev.button.x, ev.button.y)); break;
                case SDL_MOUSEMOTION: app.handle(gssui::Event::pointer_move(ev.motion.x, ev.motion.y)); break;
                case SDL_MOUSEWHEEL: app.handle(gssui::Event::scroll(-ev.wheel.y)); break;
                default: break;
            }
            redraw = true;
            got = SDL_PollEvent(&ev);
        }

        if (scripted && !run_script()) { running = false; }
        const Uint32 now = SDL_GetTicks();
        app.update(static_cast<float>(now - last) / 1000.0f);
        last = now;
        if (app.wants_quit() || g_restartRequested) { break; }

        if (startupFrames > 0) { --startupFrames; redraw = true; }
        if (startupFramesAfterOpen > 0) { startupFrames = std::max(startupFrames, startupFramesAfterOpen); startupFramesAfterOpen = 0; }   // the screen was just given back
        if (renderer && (redraw || app.needs_redraw()))
        {
            redraw = false;
            int w = 0, h = 0;
            SDL_GetRendererOutputSize(renderer, &w, &h);
            if (!canvas || w != cw || h != ch)
            {
                cw = w; ch = h;
                canvas = std::make_unique<Canvas>(w, h);
                if (texture) { SDL_DestroyTexture(texture); }
                texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            }
            app.draw(*canvas);
            SDL_UpdateTexture(texture, nullptr, canvas->pixels(), w * 4);
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, texture, nullptr, nullptr);
            SDL_RenderPresent(renderer);
        }
    }

    g_closeDisplay = nullptr; g_openDisplay = nullptr;
    if (texture) { SDL_DestroyTexture(texture); }
    if (renderer) { SDL_DestroyRenderer(renderer); }
    if (window) { SDL_DestroyWindow(window); }
    SDL_Quit();
    if (g_restartRequested)
    {
        std::fflush(nullptr);
        execv(self.c_str(), argv);   // the updated program takes over; if that fails the app simply ends and can be started again
    }
    return 0;
}
