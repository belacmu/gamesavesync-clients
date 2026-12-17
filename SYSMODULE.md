# Switch background sync: sysmodule and overlay design (2026-10-26)

Status: design only. Nothing here is built or tested on a console. Written from the user's request: sync when going to the HOME menu so syncs are repeatable, a manual trigger from the overlay menu, and extremely low memory.

## 1. The three pieces

| Piece | What it is | Runs | Memory |
|---|---|---|---|
| `GameSaveSync.nro` (exists) | The full app: screens, setup, conflicts, versions, add games | Only when launched | Normal homebrew limits, not a concern |
| **Sysmodule** (new) | Headless sync engine. No screen. | From boot, always | Fixed, tiny (target 1.5 MiB inner heap, see section 6) |
| **Overlay** (new) | A Tesla overlay (`.ovl`) for status and a manual "Sync now" | Only while the user opens the overlay | Tiny |

They share files on the SD card, not code in memory: `config.json`, `state.json`, recipes (already shared by the app) plus two new small files, `status.json` (sysmodule writes) and `request.json` (overlay and app write). No custom service needed.

## 2. What starts a sync

| Trigger | Mechanism | What it does |
|---|---|---|
| A game process exits | Process manager (`pm:dmnt` application process id, polled every 2 s while a game is running; `HookToCreateApplicationProcess` event tells us when one starts) | Sync every game whose location is that title's real save data (`nxsave:<titleid>`) |
| HOME pressed | Not settled: see open question 1. Fallback below | Sync SD-folder games at once (no lock on them); queue real-title games until the title exits |
| Overlay: Sync now | `request.json` (`{"cmd":"sync_now"}`) checked every 2 s | Everything that is allowed to run now |
| Save folder changed | The existing scan (looks at path, size and mtime, no content reads) every 20 s on power, 60 s on battery | Waits 8 s for the folder to stop changing, then syncs |
| Timer | Drive change feed (one call, about 300 ms) every few minutes | Reads a game's pointer only if the feed names it |

**Fallback for HOME.** The scan plus the 8 s settle already syncs an SD-folder game within seconds of it saving, whether or not HOME was pressed. HOME detection, if it works, only makes it immediate. The design does not depend on it.

**The real-title constraint.** Only one process can mount a given save data at a time (Switchbrew filesystem notes). A game that is only suspended at HOME most likely still holds its save, so the mount fails. The rule is therefore: for real titles, sync when the process exits, never while it runs. A failed mount is reported as "game in use" and retried, never treated as an error. Unconfirmed on hardware; this is the first thing to test (section 9).

## 3. What the sysmodule does at each trigger

Same sync rules as the app, because it runs the same code:
- Upload when this device changed and the cloud did not.
- Download when the cloud changed and this device did not, only if the game is closed and the mode allows it (section 5).
- **Conflict: never decided here.** It writes `needs_decision` into `status.json`, and the overlay and the app show it. A sysmodule has no screen, so the user decides in the app.
- Errors back off (30 s doubling to 10 minutes). Sign-in expired is a status, not a retry loop.
- Skips everything when Wi-Fi is down (`nifm`), the console is asleep, or the battery is low and not charging.


## 3b. Getting changes IN (downloads) on demand

A sysmodule cannot be told "the Mac just uploaded", so it has to ask. Layers, cheapest first:

1. **Change feed poll.** One Drive call (about 300 ms, a few KB) says which games changed. On a Switch this runs every 2 minutes while the console is awake and charging, every 5 to 10 minutes on battery. If a game is named, the job reads that game's pointer and, when the cloud is newer and the game is closed, downloads it right away. This is what keeps "latest save ready" true before you launch a game.
2. **Extra polls at the moments that matter:** when the console wakes from sleep, when a game closes (upload first, then look for anything newer), and while the HOME menu is showing (every 60 s). Cheap, because an unchanged poll is one small call.
3. **On demand from the overlay.** "Sync now" skips the timer: one feed call plus a full probe of every game, then uploads and downloads as allowed. If a title is running, its download is not applied; the overlay shows "Newer save from Mac, waiting for the game to close" and the job applies it the moment the process exits.
4. **At game launch (not solved).** The process manager can signal that an application is about to start, but delaying a launch to finish a download is not something a sysmodule can safely do, so the plan is not to block the launch. If the feed says the cloud is newer for the title being launched, the job cannot update it in time. Mitigation: layers 1 and 2 make this rare (the save is normally refreshed while the game is closed). Fallback: the overlay shows a clear "Drive has a newer save than the one this game started with" warning so the user can close, sync and relaunch, and a conflict is never created silently because the next sync compares what the game wrote against what the cloud had.

**Why downloads wait for a closed game.** A running title holds its save (the mount fails), and for SD-folder homebrew a running game keeps its save in memory and writes it back on exit, which would overwrite a freshly downloaded file and lose the update. So downloads are deferred while any application process runs. Open: homebrew started in applet mode (for example from the Album) has no application process; the job cannot see it, so SD-folder downloads in that case are a risk to test before enabling the `full` mode for such games.

**Still open:** the staleness window. A save uploaded from the Mac one minute ago is not on the Switch until the next poll. That is why the poll and wake and HOME triggers exist, and why the overlay has Sync now. A push notification path (the Mac telling the Switch) is not possible without a server of our own, so polling is the design.

## 4. Reusing code

The sysmodule is a headless build of what the UI already has, not a second engine:
- `core/` (sync rules, Drive, streaming download and upload) is used as is.
- The scheduler (`ui/src/autosync.cpp`, the Model that loads games, recipes and state) is reused by running `gssui::App` without ever calling `draw()`. This keeps the conflict rules, the settle logic, the change feed and the backoff in one place.
- New small hooks on `Platform`: `worker_stack_bytes` (the worker thread uses a 2 MB stack today; the sysmodule needs 64 to 128 KB), `on_status(json)` (so the shell can write `status.json`), and `trigger(...)` entry points on `App`: `game_closed(titleId)`, `sync_now()`, `home_pressed()`.
- Switch shell pieces already written and reused: `SdFiles` (including save data and the streaming reader and writer), `SslHttp`, `ConsoleClock`, `SdSecrets`.

Where the code lives: `shells/switch-sysmodule/` (devkitA64, libnx, NPDM JSON from devkitPro's `templates/sysmodule`), `shells/switch-overlay/` (libtesla).

## 5. Safety rules (taken from what uNSS learned the hard way)

- **Modes**, set in the app, stored in `config.json`: `observe` (default: log what it would do, upload nothing), `upload` (uploads only), `full` (uploads and safe downloads). A new install starts in `observe`.
- **Kill switch:** deleting `atmosphere/contents/<id>/flags/boot2.flag` stops it from starting; the app has a button that does this.
- **Crash markers:** it writes a marker file before each sync and removes it after. A marker found at startup means the last run crashed, and it pauses automatically and says so in `status.json`. Two crashes in a row disable it until the user re-enables it in the app.
- **Delayed start:** waits 60 s after boot before its first network use so it never competes with the system starting up.
- **One job at a time**, one open connection, no second thread beyond the worker.
- **Never touches a title's save while the title's process exists.** Checked immediately before every mount, not only at the trigger.
- **Every overwrite is preceded by the usual local backup** on the SD card (same as the app), and a restore stays a manual action in the app.
- **Log:** one small file, rotated at 64 KB.

## 6. Memory budget

The sysmodule's heap is a fixed array chosen at build time (the devkitPro template uses 0x80000 = 512 KiB; ours will be larger). Reasoning about what it must hold at peak (measured numbers are from `make membudget` in `core/`; the rest are estimates to be replaced by measurement):

| Item | Estimate |
|---|---|
| Core + App + recipes + state (headless) | about 0.3 MiB |
| Streaming download or upload buffers (measured, counting allocator) | at most about 0.45 MiB |
| zlib deflate state at the default level (not counted by the tool) | about 0.27 MiB; about 0.02 MiB at windowBits 12, memLevel 4 (output is still valid zlib, header differs) |
| zlib inflate state | about 0.04 MiB |
| HTTP: request, response body (listing and pointer JSON are small; a bundle is one compressed file) | about 0.3 MiB, up to the bundle size |
| Worker thread stack (set smaller) | 0.1 MiB |
| **Total target** | **about 1.5 MiB** with default zlib, under 1.2 MiB with small zlib |

Outside our heap: the sockets (`SocketInitConfig` with small buffers) and the TLS service (it lives in the system's `ssl` process, which is why the TLS service adapter was built first). Large bundles are the one place the budget can break: the cloud read returns a whole file. If a game's compressed bundle ever exceeds a few hundred KB the cloud read must stream to a temporary file on the SD card; this is a core change to make before supporting big saves.

How to hold ourselves to it: a build flag that logs peak heap use into `status.json`, and a ceiling test in `membudget` (already there for the conversion download).

## 7. The overlay

A Tesla overlay is a small app the user opens with the Tesla button combo; it can run on top of a game. Ours shows:
- A row per game: name, state word (In sync, Syncing, Needs your decision, Waiting for the game, Error) and when it last synced, read from `status.json`.
- **Sync now** (writes `request.json`), **Pause or resume**, and the current mode.
- No settings and no conflict resolution (the app does that). It tells the user to open the app when something needs a decision.

Unknown: how overlays and sysmodules are best linked; no online source gave the memory limit of an overlay or a documented pattern. Using plain files avoids the question.

## 8. Files

`status.json` (written by the sysmodule, at most once per change):
```
{"version":1,"mode":"observe","paused":false,"updated":1761500000,
 "busy":"","network":"ok","error":"",
 "games":{"stardew-valley":{"state":"in_sync","detail":"","checked":1761500000,"synced":1761499900,"cloud_from":"Mac"}},
 "heap_peak":1234567}
```
`request.json` (written by the overlay or the app, deleted by the sysmodule when read): `{"cmd":"sync_now"}`, `{"cmd":"pause"}`, `{"cmd":"resume"}`, `{"cmd":"sync_game","game":"stardew-valley"}`.

## 9. Test plan (no console needed first, then in this order on the console)

Off the console now:
1. Headless `App` on the Mac driven by fake triggers (the 28-check scheduler harness already does this with simulated time); add checks for `game_closed`, `home_pressed`, the modes, crash markers and `status.json` output.
2. Peak-heap ceiling checks in `membudget`.
3. Build both targets for the Switch to catch compile and NPDM problems.

On the console (each step proves the next one is safe):
1. The app's real-save adapter: does the mount work, can it list, will a write survive a reboot, does Stardew load it.
2. The app's TLS service adapter: handshake to Google, a Drive listing.
3. The sysmodule in `observe` mode: starts at boot, logs triggers, writes `status.json`, measures heap. No uploads.
4. Does a suspended game block the mount (settles the HOME question for real titles).
5. `upload` mode with Insaniquarium (SD folder), then Stardew.
6. `full` mode.
7. The overlay.

## 10. Open questions

1. **HOME detection.** libnx has home-button state in `hid.h` (shared memory) but whether a sysmodule can read it, and how it behaves while a game is suspended, is unverified. Fallback is in section 2.
2. **Suspended game and the save mount** (above).
3. **Process exit event.** `pm:dmnt` gives the application process id and a hook for creation; an exit event was not found in the documentation, so polling every 2 s while a game runs is the plan.
4. **Overlay to sysmodule link and the overlay memory limit** (files are the plan).
5. **Whether a headless `App` fits the budget.** If the Model is too heavy, split the scheduler out of `ui/` into its own small library.
6. **Title id and installation:** a title id in the sysmodule range (the template uses `0x0100000000000123`; uNSS uses `0x4200000000554E53`). Pick one that does not collide, install under `atmosphere/contents/<id>/` with `exefs.nsp` and `flags/boot2.flag`. A bad boot2 module can loop a boot, so recovery instructions go in the README before any release.
7. **Large bundles** (section 6).
8. **Low-memory zlib setting** and whether to change the default for all devices.

## 11. Built so far (2026-10-26, tested headless on a Mac; nothing on a console)

In the shared `ui/` layer (used by every shell):
- `Platform` hooks: `worker_stack_bytes`, `default_mode`, `guard_crashes`, `on_status`, `heap_peak`.
- `App` triggers: `game_closed(titleId)`, `home_pressed()`, `sync_now()`, `request(json)` (`sync_now`, `pause`, `resume`, `sync_game`), and `status_json()`.
- Modes: `observe` (looks and logs, uploads nothing, backs off 15 minutes per game), `upload` (uploads, reports a newer cloud save as "download_ready" without applying it), `full`.
- A location written `nxsave:<title id>` marks a real Switch title: it is never touched while `any_running` reports `title:<id>` (shown as `waiting_for_game`), and `game_closed` syncs it at once.
- Crash guard: a marker file is written before each sync and removed after; finding it at start pauses syncing with a reason in `status.json`. Simplification from the design: one crash pauses (the design said two); resuming clears it.
- `status.json` is emitted only when its content changes (no clock inside, so an unchanged state sends nothing).
- 55 scheduler checks pass (27 new): modes, title waiting and closing, HOME, requests, pause and resume, status emission, crash guard.
Not built: the sysmodule shell itself, the overlay, the process-manager and power hooks, the 60 s boot delay, the log rotation and the extra polls on wake and at HOME.

### Sysmodule program built (2026-10-26, compile-checked only)
- `shells/switch-sysmodule/` builds `gss-sysmodule.nsp` (about 0.5 MB) with the devkitPro template's NPDM (title id `0x4200000000475353`, full filesystem access, main thread stack 64 KB). Its source list is the headless `App` (`ui/src/app.cpp model.cpp services.cpp autosync.cpp` through symlinks in `shared/`, no screens, no fonts, no canvas; `GSS_HEADLESS`), the core, and the shared Switch adapters in `shells/switch-common/` (SD and save-data files with streaming, the TLS-service HTTP adapter, clock, secrets; libcurl compiled out with `GSS_NO_CURL`). `make headless` in `ui/` proves that list links on a Mac and runs a headless app once.
- `main.cpp`: 2 MiB inner heap (to be lowered from `heap_peak` in status.json), small socket buffers, 60 s boot delay, observe mode by default, crash guard on, 128 KB worker stack, power and "no network" through `psm` and `nifm`, running-title detection through `pm:dmnt` and `pm:info` every 2 s with `game_closed` when a title ends, `request.json` read every 2 s, `status.json` written when it changes.
- Packaged in `dist/switch/sysmodule/` with a README. `boot2.flag` is deliberately not included: the user creates it to enable start at boot (and deletes it to disable).
- The app now copies its recipes to `sdmc:/config/GameSaveSync/recipes` at start, because a sysmodule has no romfs.
- Not done: HOME detection, extra polls on wake and at HOME, log rotation, the overlay, any hardware test.

### Fewer service sessions and persistent logs (2026-10-26)
**Resident services cut.** The job now keeps only the filesystem session open all the time. The time service is opened once at start just to set the clock and closed again. Process manager (`pm:dmnt`, `pm:info`), power (`psm`) and network (`nifm`) are opened for each poll through a short-lived service-manager session (process every 3 s, power and network at most every 30 s). The sockets and the TLS service are opened on the first request and closed after 30 s idle (`SslHttp::Lifecycle`, `release_if_idle`). Account is opened only when a real save is first mounted. The app is unchanged (it opens them up front). The sysmodule image is about 0.75 MB code plus the 2 MiB heap array (still to be lowered from the logged peak).

**Logs for development.** Every log line the app produces now also goes to a file, rotated at 96 KB (`.1` keeps the previous one):
- Switch app: `sdmc:/config/GameSaveSync/log-app.txt`. Background job: `log-job.txt`. Mac: `~/.gss/log.txt`. Handheld: `<data dir>/log.txt`.
- Lines: build and firmware at start; the app's start line (version, platform, device, mode, games, data folder); every upload, download, conflict (with the cloud and local summary), error and pause; change feed events (started, which games changed, lost its place); TLS handshakes and failed requests (method, address, status, error text, never tokens or response bodies); save-data mounts (which user, result codes, commit failures); game start and close detected by the job; power and network changes; requests received; heap use every 5 minutes; "network services closed (idle)".
- `status.json` still carries the live state and `heap_peak`.
- Not logged on purpose: tokens, the client secret, response bodies, file contents.
When something goes wrong on the console, `log-app.txt`, `log-job.txt` and `status.json` are what to send back. 59 scheduler checks pass (4 new for logging).

### Overlay written and compiled (2026-10-26; compiles, not run on a console)
- `shells/common/overlay_model.hpp`: everything the overlay says and sends, with no Switch or Tesla code: it turns `status.json` plus the job's heartbeat (`alive.txt`, written every 30 s) into rows ("In sync", "Would upload (observe mode)", "Waiting for the game to close", "Needs your decision" and so on, with a banner when something needs the user) and builds the request documents (`sync_now`, `pause`, `resume`). 26 new checks in `core/tests/test_overlay.cpp` (393 core checks pass): missing files, normal and observe status, conflict and pause banners, a stale heartbeat, a missing name, bad JSON, time wording.
- `shells/switch-overlay/source/main.cpp`: the libtesla glue (one list: job line, mode, banner, a row per game, Sync now, Pause or Resume; the files are re-read every 2 s while open). `Makefile` builds `GameSaveSync.ovl` through `elf2nro`. `README.txt` explains install (`sdmc:/switch/.overlays/`) and the Tesla requirement. Written from the libtesla Tesla-Template API as I know it; names and signatures are unverified until libtesla (header only, github.com/WerWolv/libtesla) is placed in `shells/switch-overlay/libtesla` and compiled.
- The sysmodule's `status.json` now also carries each game's display name.

- **Compiled (user allowed the download):** libtesla (WerWolv/libtesla, commit f766e9b, 2023) cloned into `shells/switch-overlay/libtesla` and `make` there builds `GameSaveSync.ovl` with no changes needed to the glue. Packaged in `dist/switch/overlay/switch/.overlays/GameSaveSync.ovl` with a README. libtesla is GPLv2, so the overlay binary is GPLv2; the core, the UI layer and the other shells stay on their own (permissive) licence because the overlay is a separate program that shares no code with them except the small JSON reader and the view model. Decide the project licence before distributing the overlay.
- Still unknown on a console: that the Tesla menu lists it, that the files are readable from the overlay's sandbox, and the real layout of the rows.

### First console results (2026-10-27)
- The new app ran on the console (firmware 22.5.0). From `log-app.txt`: the console TLS service worked (handshakes to oauth2.googleapis.com and www.googleapis.com), the change feed started, a Mac-made Stardew save was downloaded and converted (JKSV-folder location, earlier session), and after choosing the real save data, `save data nxsave:0100E65002BB8000: mounted for user 1 of 6` followed by an upload of 2 files from the real Switch save and an Insaniquarium upload of 4 files. So the save-data mount, the streaming upload and the TLS adapter all work on hardware.
- Open: the mount takes the first user that has a Stardew save (user 1 of 6 here). The user must confirm that is the right profile; a user picker is needed before real-save downloads are trusted.
- Bug found: quitting the app did not return to Sphaira (the app crashed on exit). Cause (most likely): services were shut down while objects using them were still alive (the TLS connection and the sockets, the mounted save data, the account service). Fixed by running the app inside its own function so everything is destroyed first, then unmounting save data, `accountExit`, `psmExit`, `socketExit`, `romfsExit`, and logging "app exited cleanly". To be confirmed on the console.
- The overlay opens (Tesla combo is L + D-pad Down + right stick click) and shows the job as not running, as expected without the boot flag.

### Startup rule changed (2026-10-27)
The fixed 60 s sleep is gone. The job now waits until the HOME menu process (qlaunch, program id `0x0100000000001000`) exists, as sys-clk does, then 3 s more, then waits up to 180 s for a network connection (it starts anyway if there is none; the scheduler waits while offline). The log says how long each wait took ("home menu is up after ... s", "network is connected after ... s of waiting"). Compile-checked and uploaded; to be seen on the console.

### First job run on the console (2026-10-27) and the bug it showed
- Log from the console (`log-job.txt`): started, HOME menu up after 11.5 s, network connected after 8.0 s, app start line (mode observe, both games), power: battery, heap peak 226 KiB in the first minutes, `game started: <title id>` seen by the process-manager poll. The new start rule worked.
- Failure: every sync said `ssl initialize failed (0xe401)` and `account service failed (0xe401)`. 0xE401 is `KernelError_InvalidHandle`: the TLS and account services were started after the job had closed its service-manager session (the session was scoped around the socket service only). The overlay therefore showed "Problem" for both games.
- Fix: the TLS adapter's lifecycle has `begin`/`end` hooks that bracket every service start (sockets, TLS), and the save-data adapter has `set_service_scope` for the account service; the job supplies a counted service-manager session for both. Compile-checked and uploaded; needs a reboot to load.

### Third run (2026-10-27): what works in the background job on the console
- Works: start rule (HOME menu 11.4 s, network 8.0 s), the app starts in observe mode, power, game start and close detection, a nifm network request reaching state 3 (available), the account service in its **system** flavour (the application flavour `acc:u0` fails with 0x2c7c in a non-application process, so the adapter falls back), and the real Stardew save mounting for user 1 of 6.
- Still failing: the address lookup (`getaddrinfo`) returned "System busy, try again., code 11" for oauth2.googleapis.com all three times in the first second after the network request. Change: the lookup is retried up to 8 times a second apart when it returns that code (or EAI_AGAIN/EAI_SYSTEM). If it still fails after a few seconds of retries, the log will say so with timings and the next step is to look at the resolver and `nsd` services in a non-application process.

### Cause of the failed address lookups (found in uNSS's source, 2026-10-27)
The console's resolver service (`sfdnsres`) has no initialisation call: libnx's `getaddrinfo` asks the service manager for the service on every lookup, so a process that has closed its service-manager session gets "System busy, try again" (code 11) from every lookup. uNSS documents the same thing ("closing SM would make getaddrinfo fail silently") and keeps its session open. Waiting and retrying (tried in the third run) could never have fixed this. Fix: the job opens its service-manager session when the network services open and keeps it until they close (the retry loop was cut to 3 tries). Other points from uNSS worth copying later: it opens network services only when a round found something to upload, waits for the connection with `nifmGetInternetConnectionStatus` once a second up to 180 s (measured about 16 s), and keeps services open once opened because reopening re-allocates buffers from the system pool; it opens `pm:dmnt` early and uses the system flavour of the account service.


## The virtual Switch (Mac, `shells/switch-sim`)
The job's own `main.cpp`, the Switch adapters (`switch-common`), the shared app and the core are compiled on the Mac against a stand-in `switch.h` (`include/`). "sdmc:" and "gsssave:" are plain folders inside a throwaway world directory, the clock runs 60x faster than real time (`vs_wall_now`, `svcSleepThread`), and "Google" is the fake Drive server (`core/wire`). Each scenario runs in its own process.
Rules the stand-in enforces (any break is recorded and fails the scenario): a service can only be started while an sm session is open (else 0xE401); address lookups need an open sm session (else code 11); the application flavour of the account service is refused to the job (0x2c7c); a save cannot be opened while its game runs; only one save mounted at a time; a mounted save is a working copy and only fsdevCommitDevice makes changes permanent; a game cannot start while the job still holds its save mounted; TLS verification must be on at the handshake; at the end no service, TLS connection, mount or sm session may be left open and the heap (operator new) stays under the job's 2 MiB.
Scenarios: boot and upload (waits for HOME, then network), network flap (offline change goes up later), game running (nothing touched until the game closes), Drive to Switch (Mac change arrives converted in the real save, committed), commit refused (real save untouched, error reported, backup made).
