// GameSaveSync background job (a Switch sysmodule): runs the same sync engine as the app, with no screen.
// Design: SYSMODULE.md. Status goes to sdmc:/config/GameSaveSync/status.json; requests come in as request.json.
#include "adapters.hpp"
#include "log.hpp"
#include "sslhttp.hpp"
#include "gssui/app.hpp"
#include "gss/json.hpp"
#include "zlibcodec.hpp"

#include <switch.h>

#include <malloc.h>
#include <sys/stat.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

// ---- sysmodule plumbing --------------------------------------------------------------------------------------------

#define INNER_HEAP_SIZE 0x200000   // 2 MiB to start; lower it once status.json's heap_peak shows what is really used

extern "C"
{
    void __libnx_init_time(void);   // in libnx, not in its headers
    u32 __nx_applet_type     = AppletType_None;
    u32 __nx_fs_num_sessions = 1;

#ifndef GSS_SIM   // the Mac simulator (shells/switch-sim) has its own heap
    void __libnx_initheap(void)
    {
        static u8 inner_heap[INNER_HEAP_SIZE];
        extern void *fake_heap_start;
        extern void *fake_heap_end;
        fake_heap_start = inner_heap;
        fake_heap_end   = inner_heap + sizeof(inner_heap);
    }
#endif

    void __appInit(void)
    {
        if (R_FAILED(smInitialize())) { diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM)); }
        if (R_SUCCEEDED(setsysInitialize()))
        {
            SetSysFirmwareVersion fw;
            if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) { hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro)); }
            setsysExit();
        }
        if (R_FAILED(fsInitialize())) { diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_FS)); }
        fsdevMountSdmc();
        if (R_SUCCEEDED(timeInitialize())) { __libnx_init_time(); timeExit(); }   // the clock is set once; no time session stays open
        smExit();
    }

    void __appExit(void)
    {
        fsdevUnmountAll();
        fsExit();
    }
}

// ---- hooks for the shared app --------------------------------------------------------------------------------------

namespace
{
    constexpr const char *DATA = "sdmc:/config/GameSaveSync";

    // Services are opened only for the moment they are needed, so this process keeps as few service sessions as possible
    // (an exhausted service manager is what makes homebrew launches panic).
    // A shared service-manager session for the places that need one around code they do not control (nesting is counted).
    int g_smDepth = 0;
    void sm_begin() { if (g_smDepth++ == 0) { smInitialize(); } }
    void sm_end() { if (--g_smDepth == 0) { smExit(); } }

    struct ScopedSm
    {
        ScopedSm() { ok = R_SUCCEEDED(smInitialize()); }
        ~ScopedSm() { if (ok) { smExit(); } }
        bool ok{false};
    };

    NifmRequest g_nifmRequest;     // the "I am using the network" request, open while the network services are up
    bool g_nifmRequestOpen = false;

    size_t g_heapPeak = 0;
    void note_heap()
    {
        const struct mallinfo info = mallinfo();
        if (static_cast<size_t>(info.uordblks) > g_heapPeak) { g_heapPeak = static_cast<size_t>(info.uordblks); }
    }

    double now_seconds() { return static_cast<double>(armTicksToNs(armGetSystemTick())) / 1e9; }

    // Power and network are read at most every 30 seconds, each through a short-lived service session.
    gssui::PowerState g_power;
    double g_powerAt = -1000;
    bool g_loggedPower = false;

    gssui::PowerState read_power()
    {
        const double now = now_seconds();
        if (now - g_powerAt < 30) { return g_power; }
        g_powerAt = now;
        gssui::PowerState p;
        ScopedSm sm;
        if (sm.ok)
        {
            if (R_SUCCEEDED(psmInitialize()))
            {
                PsmChargerType charger = PsmChargerType_Unconnected;
                u32 percent            = 100;
                if (R_SUCCEEDED(psmGetChargerType(&charger))) { p.on_battery = charger == PsmChargerType_Unconnected; }
                if (R_SUCCEEDED(psmGetBatteryChargePercentage(&percent))) { p.low_power = p.on_battery && percent < 15; }
                psmExit();
            }
            // No network counts as "nothing can run": the scheduler then simply waits.
            if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User)))
            {
                NifmInternetConnectionType type{};
                u32 strength{};
                NifmInternetConnectionStatus status{};
                if (R_FAILED(nifmGetInternetConnectionStatus(&type, &strength, &status)) || status != NifmInternetConnectionStatus_Connected) { p.asleep = true; }
                nifmExit();
            }
        }
        if (!g_loggedPower || p.on_battery != g_power.on_battery || p.low_power != g_power.low_power || p.asleep != g_power.asleep)
        {
            gssnx::log("power: %s%s%s", p.on_battery ? "battery" : "charging", p.low_power ? ", low" : "", p.asleep ? ", offline (waiting)" : "");
            g_loggedPower = true;
        }
        g_power = p;
        return p;
    }

    // The application (game) process that is running, as a lower-case hex title id; "" if none.
    std::mutex g_pmLock;   // one at a time: the main loop and the worker thread both ask the process manager
    std::string running_title()
    {
        std::lock_guard<std::mutex> pmGuard(g_pmLock);
        ScopedSm sm;
        if (!sm.ok) { return {}; }
        std::string result;
        if (R_SUCCEEDED(pmdmntInitialize()))
        {
            if (R_SUCCEEDED(pminfoInitialize()))
            {
                u64 pid = 0, tid = 0;
                if (R_SUCCEEDED(pmdmntGetApplicationProcessId(&pid)) && R_SUCCEEDED(pminfoGetProgramId(&tid, pid)))
                {
                    char text[24];
                    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(tid));
                    result = text;
                }
                pminfoExit();
            }
            pmdmntExit();
        }
        return result;
    }

    // The running title: written by the main loop, read by the worker thread through any_running (and by frontend_visible), so every access takes the lock.
    std::mutex g_titleLock;
    std::string g_currentTitle;
    std::string current_title() { std::lock_guard<std::mutex> guard(g_titleLock); return g_currentTitle; }

    // The title the homebrew loader runs in: the one that was up while the app was open (the app and every program it starts run inside it). Kept by the main loop.
    std::string g_loaderTitle;
    bool g_appOpen = false;
    bool any_running(const std::vector<std::string> &names)
    {
        // Real titles are told apart by "title:<id>": a retail game, or the forwarder a homebrew program is started through (the console treats it as a title of its own,
        // so a play session of a homebrew program can end when the program does).
        std::string title, loader;
        bool appOpen;
        { std::lock_guard<std::mutex> guard(g_titleLock); title = g_currentTitle; loader = g_loaderTitle; appOpen = g_appOpen; }
        if (title.empty()) { return false; }
        for (const std::string &name : names)
        {
            if (name.compare(0, 6, "title:") == 0 && name.substr(6) == title) { return true; }
            // A homebrew program the app started by its file (reVC, a port): no title of its own. It is running while the loader's title is up and the app is not open
            // (the app is what the loader brings back when the program ends).
            if (name == "switch:homebrew" && !loader.empty() && title == loader && !appOpen) { return true; }
        }
        return false;
    }

    // The HOME menu (qlaunch) is a process with a fixed program id; once it exists the system has finished starting.
    void wait_for_home_menu()
    {
        constexpr u64 QLAUNCH = 0x0100000000001000ULL;
        for (;;)
        {
            {
                ScopedSm sm;
                if (sm.ok && R_SUCCEEDED(pmdmntInitialize()))
                {
                    u64 pid = 0;
                    const bool up = R_SUCCEEDED(pmdmntGetProcessId(&pid, QLAUNCH));
                    pmdmntExit();
                    if (up) { return; }
                }
            }
            svcSleepThread(500'000'000LL);
        }
    }

    bool network_up()
    {
        ScopedSm sm;
        if (!sm.ok || R_FAILED(nifmInitialize(NifmServiceType_User))) { return false; }
        NifmInternetConnectionType type{};
        u32 strength{};
        NifmInternetConnectionStatus status{};
        const bool up = R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)) && status == NifmInternetConnectionStatus_Connected;
        nifmExit();
        return up;
    }
} // namespace

int main()
{
    mkdir("sdmc:/config", 0777);
    mkdir(DATA, 0777);
    gssnx::log_init(std::string(DATA) + "/log-job.txt", "job");
    gssnx::log("---- background job started: build %s %s, firmware %u.%u.%u, inner heap %u KiB", __DATE__, __TIME__, HOSVER_MAJOR(hosversionGet()), HOSVER_MINOR(hosversionGet()), HOSVER_MICRO(hosversionGet()), static_cast<unsigned>(INNER_HEAP_SIZE / 1024));

    gssnx::SdFiles files;
    files.unpack_limit = 256u << 10;   // this job has a 2 MiB heap: a compressed save longer than this is unpacked with a scratch file on the card
    gssnx::SslHttp::Lifecycle net;
    // The address-lookup service has no start-up call: every lookup asks the service manager for it again, so the service-manager
    // session must stay open for as long as the network is in use (it is released in net.close below).
    net.open  = []()
    {
        sm_begin();
        static const SocketInitConfig socketConfig = {
            .tcp_tx_buf_size     = 0x4000,
            .tcp_rx_buf_size     = 0x8000,
            .tcp_tx_buf_max_size = 0x10000,
            .tcp_rx_buf_max_size = 0x10000,
            .udp_tx_buf_size     = 0x800,
            .udp_rx_buf_size     = 0x800,
            .sb_efficiency       = 1,
            .num_bsd_sessions    = 1,
            .bsd_service_type    = BsdServiceType_User,
        };
        const Result rc = socketInitialize(&socketConfig);
        if (R_FAILED(rc)) { gssnx::log("socket service failed (0x%x)", rc); sm_end(); return false; }
        // A process that wants to use the network says so to the network manager with a request (an application gets this for free).
        const Result nifm = nifmInitialize(NifmServiceType_User);
        if (R_SUCCEEDED(nifm) && R_SUCCEEDED(nifmCreateRequest(&g_nifmRequest, true)))
        {
            nifmRequestSubmit(&g_nifmRequest);
            NifmRequestState state = NifmRequestState_Invalid;
            for (int i = 0; i < 25 && R_SUCCEEDED(nifmGetRequestState(&g_nifmRequest, &state)) && state != NifmRequestState_Available; ++i) { svcSleepThread(200'000'000LL); }
            gssnx::log("network request: state %d", static_cast<int>(state));
            g_nifmRequestOpen = true;
        }
        else { gssnx::log("network request could not be made (0x%x)", nifm); }
        return true;
    };
    net.close = []()
    {
        if (g_nifmRequestOpen) { nifmRequestClose(&g_nifmRequest); nifmExit(); g_nifmRequestOpen = false; }
        socketExit();
        sm_end();
    };
    gssnx::SslHttp http(net);
    gssnx::ConsoleClock clock;
    gss::ZlibCodec codec;
    gssnx::set_service_scope(&sm_begin, &sm_end);   // the account service is started by the save-data adapter
    gssnx::SdSecrets secrets(std::string(DATA) + "/secrets.json");
    gssui::DriveService drive(http, secrets, clock, files, {std::string(DATA) + "/google_client.json", "sdmc:/config/SaveSync/client_secret.json"},
                                {std::string(DATA) + "/rclone.conf", "sdmc:/config/SaveSync/rclone.conf"});   // Carryover's Google login, if its rclone.conf is copied here

    gssui::Platform p;
    p.id                 = "switch";
    p.data_dir           = DATA;
    p.recipe_dirs        = {std::string(DATA) + "/recipes"};   // the app copies its recipes here; there is no romfs in a sysmodule
    p.default_device     = "Switch";
    p.controller_style   = true;
    p.default_mode       = "upload";                           // a new install only uploads (never replaces a save by itself) until the user chooses "full" in the app
    p.choose_user        = [](const std::string &id) { gssnx::set_preferred_user(id); };   // the profile chosen in the app
    p.role               = "job";                              // keeps out of the app's way (see AutoSync): no syncing while the app is open
    p.guard_crashes      = true;
    p.uptime_seconds     = []() { return now_seconds(); };   // since the console started: tells a restart from a crash when a sync marker is found
    p.worker_stack_bytes = 128 * 1024;
    p.power              = read_power;
    p.any_running        = any_running;
    p.selftest           = []() -> std::vector<gssui::SelfCheck>
    {
        // What only the job can tell: that it can mount the real save for the chosen profile, from its own (system-module) context, and where it writes toasts.
        std::vector<gssui::SelfCheck> out;
        struct stat st{};
        out.push_back({"Job: Ultrahand notification folder exists", stat("sdmc:/config/ultrahand/notifications", &st) == 0, ""});
        out.push_back({"Job: game running right now", true, current_title().empty() ? "none (the menu is up)" : current_title()});
        return out;
    };
    gssnx::set_mount_guard([](unsigned long long titleId)
    {
        char text[24];
        std::snprintf(text, sizeof(text), "%016llx", titleId);
        return running_title() == text;   // a fresh look, not the main loop's last one
    });
    // The same signal every platform gives the shared scheduler: is the system's own menu on screen (no game running)? The scheduler checks the saves as
    // soon as it comes back (see AutoSync, frontend_visible).
    p.frontend_visible   = []() { return current_title().empty(); };
    p.on_status          = [&files](const std::string &json) { files.write(DATA, "status.json", json); };
    // Ultrahand (the Tesla overlay menu's successor) shows a toast for each small JSON file in /config/ultrahand/notifications. The job drops one when a save
    // has been uploaded or updated, so the player sees it wherever Ultrahand can draw. Only if that folder exists (Ultrahand is installed).
    p.announce           = [&files](const std::string &line)
    {
        static int counter = 0;
        const std::string dir = "sdmc:/config/ultrahand/notifications";
        if (!files.exists(dir)) { return; }
        gss::Json doc = gss::Json::object();
        doc.set("text", line).set("title", "GameSaveSync").set("font_size", 24).set("split_type", "word").set("alignment", "left").set("duration", 6000).set("show_time", "true");
        files.write(dir, "GameSaveSync-" + std::to_string(static_cast<long long>(std::time(nullptr))) + "-" + std::to_string(++counter) + ".notify", doc.dump(false));
    };
    p.on_log             = [](const std::string &line) { gssnx::log_text(line); };
    p.heap_peak          = []() { return g_heapPeak; };
    // Games started from the HOME menu or a shortcut: the job holds their saves while they run, takes the cloud lock, and uploads when the title closes. (Holding the console
    // awake for the upload is not done here: it needs the sleep service's own handshake, which has not been tried on a console.)
    p.watch_games = true;
    p.scan_seconds_ac = 20;  p.scan_seconds_battery = 60;
    p.poll_seconds_ac = 120; p.poll_seconds_battery = 600;
    p.files = &files;
    p.clock = &clock;
    p.codec = &codec;
    p.cloud = &drive;

    // Start when the system is ready, not after a fixed delay: first the HOME menu process exists, then (for a while, not forever)
    // the network is connected. If the network never comes up the app still starts; the scheduler waits while offline.
    {
        const double began = now_seconds();
        wait_for_home_menu();
        gssnx::log("home menu is up after %.1f s", now_seconds() - began);
        svcSleepThread(3'000'000'000LL);   // let the system settle for a moment after the menu appears
        const double netWait = now_seconds();
        while (!network_up() && now_seconds() - netWait < 180) { svcSleepThread(2'000'000'000LL); }
        gssnx::log("%s after %.1f s of waiting", network_up() ? "network is connected" : "network still not connected, starting anyway", now_seconds() - netWait);
    }

    gssui::App app(p);
    gssnx::log("default mode: %s (config.json \"mode\" overrides); the system is ready, starting the app", p.default_mode.c_str());
    std::string lastTitle;
    double lastHeapLog = now_seconds(), lastAlive = -1000;
    double last = now_seconds(), nextWatch = 0;
    for (;;)
    {
        const double now = now_seconds();
        if (now >= nextWatch)
        {
            nextWatch = now + 1.0;   // look at the running title every second (a game started a moment ago must not be missed by a sync)

            // A game that was running and is not any more: its save is free, so sync it.
            const std::string title = running_title();
            if (title != lastTitle)
            {
                if (!title.empty()) { gssnx::log("game started: %s", title.c_str()); }
                if (!lastTitle.empty()) { gssnx::log("game closed: %s (the shared \"back at the menu\" check follows)", lastTitle.c_str()); }
            }
            lastTitle = title;
            {
                // The app is open while its heartbeat file is fresh (it removes the file when it ends); the title running then is the homebrew loader's.
                std::string stamp;
                const bool open = files.read(DATA, "app-open.txt", stamp) && !stamp.empty() && std::fabs(static_cast<double>(std::time(nullptr)) - std::atof(stamp.c_str())) < 20;
                std::lock_guard<std::mutex> guard(g_titleLock);
                g_currentTitle = title;
                g_appOpen = open;
                if (open && !title.empty()) { g_loaderTitle = title; }
            }

            // A request left by the overlay or the app.
            std::string request;
            if (files.read(DATA, "request.json", request))
            {
                files.remove(DATA, "request.json");
                gssnx::log("request: %s", request.substr(0, 120).c_str());
                app.request(request);
            }
        }
        app.update(static_cast<float>(now - last));
        last = now;
        note_heap();
        if (now - lastAlive > 30)
        {
            // A heartbeat, so the overlay can tell "running and quiet" from "not running" (status.json only changes when something does).
            lastAlive = now;
            char stamp[32];
            std::snprintf(stamp, sizeof(stamp), "%lld", static_cast<long long>(std::time(nullptr)));
            files.write(DATA, "alive.txt", stamp);
        }
        http.release_if_idle(30);
        if (now - lastHeapLog > 300) { lastHeapLog = now; gssnx::log("heap in use %u KiB, peak %u KiB", static_cast<unsigned>(static_cast<size_t>(mallinfo().uordblks) / 1024), static_cast<unsigned>(g_heapPeak / 1024)); }

        double wait = app.busy() ? 0.2 : std::min(2.0, std::max(0.2, app.next_wake_seconds()));
        svcSleepThread(static_cast<s64>(wait * 1e9));
    }
    return 0;
}
