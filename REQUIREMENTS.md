# GameSaveSync requirements (running list)

Kept here so every session and client works from the same list. Add new ones with the date.

> This file is a dated log: a line says what was true on the day it was written. For what works on a Switch today, read `SWITCH_STATUS.md`.

## Decided

- **Per game recipes.** One small file per game: where saves live on each platform, what to include, what to exclude. No conversion unless a game needs it. (2026-10-21)
- **Settings are not synced by default.** Saves only. Per game opt-in later, since settings are often device specific. (2026-10-21)
- **Reuse existing code.** Prefer MIT or GPL projects (OpenSave, NX Save Sync, JKSV, rclone) over new code. Make as few new things as possible. (2026-10-21)
- **Supported game versions are declared per recipe.** Refuse a sync across unsupported versions, never guess. (2026-10-21)
- **Ask which save to keep** when both sides changed since the last sync, showing farm or profile name, date and where each came from. (2026-10-21)
- **Google Drive is a wish, not a requirement.** Storage stays swappable; a Cloudflare Worker with R2 is the fallback. (2026-10-21)

## Backups (added 2026-10-21)

- **Keep a couple of backups per system** (per device, for example the Mac and each Switch), so a bad sync from one device cannot overwrite the only good copy.
- Backups must exist for both directions: before a device overwrites its local save, and before a device replaces the cloud copy.
- Pruned to a small fixed number per device (start with the last 2 to 3). Exact number to be decided, make it a setting.
- Applies to the Switch app as well as the Mac tool.

### Storage design (2026-10-21)

Per game on the remote: `latest.json` (pointer to the newest version) and `versions/<device>__<stamp>/` (save files plus manifest.json, one folder per upload). Every device downloads whatever `latest.json` points to, whichever device made it. Each device keeps its last N versions (default 5, `--keep`, or `keep` in the recipe); the version `latest.json` points to is never pruned. Ordering comes from the pointer and each device's last-synced fingerprint, not from clocks. The fingerprint is SHA-256 of sorted `name<TAB>sha256<NEWLINE>` lines, simple to reproduce on the Switch. Local backups taken before a device overwrites its own saves are also pruned to N.

### Status against the backup requirement

- **Mac tool (`savesync.py`):** done and tested with two simulated devices on a fake cloud (per-device pruning, latest from anywhere, conflict prompt, local backups). Not yet run against real Drive; the old test layout there (manifest.json and files directly in `insaniquarium/`) is ignored by the new tool.
- **Switch app (2026-10-21):** built (`switch/source/savesync.cpp`, same layout, fingerprint, per-device pruning, protected conflict versions, on-screen A/B/Y prompt, local backups pruned to N) but NOT yet run on a Switch. It logs two self-test values at start that must match Python: sha256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad and fingerprint of {a.dat:x, b.dat:y} = 01f07b38b5ff7876e8c443c1ba6d4fd8b52e68d86dbb721c7be7108c36d1ccea. The recipe is hardcoded for Insaniquarium for now. Version pruning on the Switch uses Drive's permanent delete (JKSV's delete_item), unlike the Mac tool, which goes to the trash. *(Superseded: see `SWITCH_STATUS.md`.)*
- **Conflicts (done in the Mac tool, 2026-10-21):** when both sides changed since the last sync, the user picks which save becomes the active one; the other is always preserved on Drive as its own version and listed in `protected.json`, so pruning never removes it. A device with an unresolved conflict never overwrites anything: with no answer it skips and changes nothing. Emergency tools: `--list` shows every version (marking ACTIVE and kept ones), `--restore <version>` puts an old version into this device's folder (after a local backup) and makes it the active save for every device.
- **Still to decide:** how a protected version is removed once the user is happy (nothing does it automatically yet).

## Open

- Number of backups per device to keep.
- Whether backups live on Drive, on the device, or both. Today: Mac keeps both, Switch neither.
- How a device is named in `_history` (the Mac tool already records the device name in the manifest).


## Build status (2026-10-24)

The shared core now exists and is tested: `core/` (C++17, no platform code, plain `make test`, 178 checks run under memory-error checking).

- **Core modules:** JSON, SHA-256, glob and path safety, recipe parser (the simplified v1 format), snapshot and fingerprint, cloud interface with a folder-backed cloud, the Drive layout, the sync engine (plan, execute, conflicts, pruning, backups, restore), and a Google Drive backend written fresh (device sign-in, token refresh, back-off, paging, oldest-duplicate-wins, trash instead of delete).
- **Tests:** in-memory file system and fake Google Drive server in `core/testsupport/`. Failure injection covers a write failing mid-upload, a tampered cloud file, a manifest with a path outside the save folder, a revoked sign-in, rate limits, and duplicate folders.
- **Mac app:** `shells/desktop/` builds `gss` (command line: login, add, games, status, sync, versions, restore, config). The cloud is Google Drive or a plain folder (`GSS_CLOUD=folder:/path`). Tested end to end on real files, and the C++ core and the Python prototype read each other's cloud data both ways, including a conflict.
- **Switch app:** `shells/switch/` builds `GameSaveSync.nro` (1.4 MB) on the same core: console menu (games, add or choose folder, sync, check only, versions and restore, sign-in, settings), A/B/Y conflict prompt, certificate checking ON (CA bundle inside the app), reuses the old test app's saved sign-in. Compiles; NOT run on a Switch yet. Real Switch titles (Stardew) show as not supported. *(Superseded: see `SWITCH_STATUS.md`.)*
- **Knulli (RG34XXSP):** built 2026-10-24: `dist/knulli/` holds a static aarch64 `gss` (7 MB), the CA bundle, the Insaniquarium recipe, a Ports-menu launcher `GameSaveSync.sh` (runs `gss sync --all`, writes a log, shows it if the device has a viewer) and a README. Tested only in an arm64 Linux container (TLS to Google OK, two simulated handhelds sync, a conflict is skipped and reported), NOT on a real handheld. The Knulli save path for the PortMaster Insaniquarium port is a guess.
- **Handheld-friendly commands added:** `gss sync --all` (no questions; conflicts are skipped and reported) and `gss add ... --yes`.
- **Not tested yet:** the Mac app against the real Google Drive (needs a one-time `gss login`), the Switch app on hardware, and Knulli. *(Superseded: see `SWITCH_STATUS.md`.)*
- **Stardew:** kept in the plan only (draft recipe in `recipes/draft/`), not built.

## Update 2026-10-25

- **Stardew:** real Switch backup found and analysed (see DESIGN.md). The farm file is zlib-compressed on the Switch and plain XML on the PC, so conversion steps (`zlib_inflate`, `zlib_deflate`) were built into the core, the recipe (`recipes/draft/stardew-valley.v1.json`), and all three shells. Core: 250 checks pass. Verified with the real save in the Mac app and in the arm64 Linux build; not yet loaded in the real game.
- **Switch app uploaded** to `/switch/GameSaveSync/GameSaveSync.nro` (with the Insaniquarium and Stardew recipes). Not yet run on the console. *(Superseded: see `SWITCH_STATUS.md`.)*
- **Open:** JKSV must be set to folder backups; the real save-data adapter; the "link to an existing game" screen.
- **Stardew Switch to PC confirmed in the real game (2026-10-25):** the converted farm loaded in Steam Stardew on the Mac. Mac needs Rosetta 2 (installed by the user; the Mac build is Intel-only). The Mac saves folder `~/.config/StardewValley/Saves` is confirmed as the path the game reads. Still untested: PC to Switch (a JKSV restore of a converted save).

## Requirement change 2026-10-25: automatic sync (user)

Nobody should have to choose to sync: it happens any time the app is open, and continuously on the Mac without wasting battery. Supersedes "manual sync only" (see DESIGN.md "Change 2026-10-25" for the rules: automatic uploads and safe downloads, conflicts always wait for the user, battery-aware polling with a cheap probe, pause switch, Sync now kept as a fallback).
- **Interface built (2026-10-25):** shared `ui/` layer with every screen and the automatic sync scheduler, tested headless (22 scheduler behaviours, screenshots of all screens at both sizes). Core now has a cheap probe and signature (294 checks). Mac, Switch and Linux handheld shells still to write.

## User notes 2026-10-25 (after first real Mac and Switch runs)

- **Confirmed:** Insaniquarium synced Mac to Drive to Switch with the new Switch GUI, a change was made, and it synced back. The round trip works on real hardware.
- **Speed (to fix):** syncing and resolving conflicts feel very slow. Profile first (Drive round trips per file, listing, probe) before changing anything.
- **Versions screen (to fix):** it does not show which device a save came from. Every version must show its source device, time and size.
- **Provenance (later):** always show where a save came from; later a history or "tree" view of where saves were changed and which device each came from. Keep the guarantee that the last N saves per device stay available.

## Speed work, state at end of session 2026-10-25

Measured on real Drive (Mac, trace with `GSS_TRACE=1`): each Drive call is about 300 ms, each upload about 1.2 s, the 3.4 MB Stardew farm file up to 5 s. An upload sync was about 14 requests and 10 to 14 s.
- **Done (in code, tests pass):** curl handle reused per thread (no new TLS handshake per request); access token and folder ids shared between jobs (`DriveShared`), with stale ids detected and retried; new folders no longer listed; NotFound reads no longer reset the cache; trace output via `GSS_TRACE=1`.
- **Done in core, NOT yet built into the apps or tried on real Drive:** each version is stored as one compressed file (`bundle.zlib`, named in the manifest) instead of one cloud file per save file. Old per-file versions still read. The Python prototype cannot read bundles.
- **To do:** rebuild Mac app and Switch GUI (`make` in `shells/mac-app` and `shells/switch-gui`, upload nro by FTP); re-measure with the trace; consider parallel uploads, persisting folder ids across restarts, a core test for the shared id cache and stale-id retry; Versions screen showing source device; then provenance view.
- **Side effects to know:** two trailing newlines were appended to the Mac Stardew farm file to test uploads (harmless XML whitespace; original copy in the session scratchpad `stardew-backup/`). Drive has extra versions from those tests.

### Speed result 2026-10-26
With version bundles, the Mac app uploaded a Stardew change in 4 requests (new folder, bundle, manifest, latest.json), about 5.6 s total, down from 10 to 14 s. Idle checks cost about 2 requests per game. Remaining ideas: fold the manifest into the bundle upload or upload them in parallel, remember folder ids across restarts, avoid reading latest.json twice per sync. The Versions screen reads one manifest per version (slow with many versions); it now shows the source device first ("From Switch"), falling back to the folder name. Known UI bug: long screen titles overlap the Drive badge in the header. The screenshot harness's "versions" shot shows the folder picker instead; fix it.

### Light and fast investigation 2026-10-26
- **Measured (Mac app, idle, signed in, two games):** 0.0% CPU, 0 idle wake-ups, about 64 MB memory (mostly the Cocoa window), 1.5 MB binary; Switch app 2.4 MB (2.3 MB of that is the embedded font).
- **Biggest remaining cost is polling:** about 2 Drive calls per game per check (list the game folder, read latest.json), about 1 s per game. **Finding:** the Drive changes feed works under the drive.file scope and reports the app's own uploads (new version folder, bundle, manifest, latest.json with its parent folder). One call of about 300 ms covers every game. Plan: keep a change token, poll `changes.list`, and read a game's latest.json only when its folder shows up in the feed. Cost per check then stays flat as games are added.
- **Version compatibility:** manifests now carry `format` (1 per-file, 2 bundled); a manifest with a newer format than the app knows is refused instead of misread; older versions still read. Not yet done: a `format` on latest.json and protected.json, a plain-words message ("made by a newer GameSaveSync, update this app"), and a test with a made-up future format.
- **Device name:** was "this-device" in every version until set by hand; now defaults to the Mac's name or "Switch". Needs a rename path for old versions only if wanted.

### Cross-platform compatibility check 2026-10-26 (Mac, Switch, Linux handheld)
- **Insaniquarium:** identical `.dat` files on Mac and Switch (confirmed in practice both ways). Linux handheld: same files expected, save path on Knulli unconfirmed (probe script will find it). No conversion.
- **Stardew:** PC and Linux use plain XML in `~/.config/StardewValley/Saves`; the Switch farm file is the same XML zlib-compressed. Recompressing the real Switch farm with our codec gives a valid zlib stream with the same header (78 9c) and size within 9 bytes of the original. Switch to PC confirmed in the real game; PC to Switch (JKSV restore) still untested.
- **Game version is the real risk:** the PortMaster Stardew port is reported as 1.6.9 while Steam and the Switch are 1.6.15, and a muOS forum post says newer PC saves do not load in that port. The save records its version (`<gameVersion>1.6.15` in the farm file). Plan: recipes declare a minimum and maximum game version per location, the app reads the version from the save, and on a mismatch it warns in plain words but never forbids ("assist, don't forbid").
- **Paths:** keep names byte-exact (Linux is case sensitive, the Switch SD card is not); never rename files in transit. Line endings and byte order need no handling (little-endian everywhere, XML untouched).

### Change-feed polling built 2026-10-26
- Idle checks are now one `changes.list` call (about 300 ms) for every game together, instead of about 2 calls per game. Only games whose `latest.json` changed are looked at; our own uploads show up too and cost one cheap probe. If the cloud cannot say (other services, a stale position) the app falls back to checking every game. `GSS_POLL_SECONDS=n` overrides the poll interval for testing in the Mac app.
- Found while testing: a kept-alive connection hung for the full 120 s timeout after a long upload. HTTP now gives up on a stalled connection after 25 s and retries once on a fresh connection (Mac and Switch adapters).
- Scheduler tests added (28 checks): a quiet cloud costs only feed calls and never opens a game folder; a game named by the feed is synced; a cloud with no feed falls back to checking every game. Still no test for the Drive id cache retry or the real Drive feed parsing.

### Real Switch save data (built 2026-10-26, untested on hardware) *(Superseded: see `SWITCH_STATUS.md`.)*
- Recipe location `switch-save` for Stardew (path `nxsave:0100E65002BB8000`) with the same zlib conversions as the JKSV bridge. The Switch adapter mounts the title's save data for the first user that has one (`fsOpenSaveDataFileSystem`, mounted as `gsssave:`), reads and writes it directly, writes in place (no temp files) and commits after every write or remove. Nothing here is JKSV code. The local backup before any overwrite is still made on the SD card first.
- Needs on the console: close the game first; take a JKSV backup before the first overwrite; first run is the real test (mount works? files listed? a write survives a reboot and the game loads it?). If the mount fails the location simply shows as not found and the JKSV bridge location still works.
- Open: choosing between several users with a save; the app does not yet warn when the game is running (a Switch cannot run both at once, so a running game means the app was launched over it).
- New `GameSaveSync.nro` built at `shells/switch-gui/` (not uploaded; Switch unavailable). *(Superseded: see `SWITCH_STATUS.md`.)*

### Linux handheld (Knulli) next steps
- Needs the user to run `dist/knulli/probe.sh` on the RG34XXSP (Ports menu or SSH) and send back `probe-result.txt` (display, input devices, libraries, save paths). Then build the framebuffer + evdev shell.

### Linux handheld shell (SDL2, built 2026-10-26)
- `shells/linux-sdl/`: one shell for every Linux handheld (Knulli, muOS, ROCKNIX, Steam Deck, desktop Linux), and it also runs on a Mac for testing (`make`, then `GSS_WINDOWED=1 build/gss-handheld`). Nothing about one device is built in: the screen size comes from SDL2 (KMS/DRM, fbdev, X11 or Wayland, whatever the device has), the buttons come from SDL's game controller database (PortMaster and the distro ship it; `gamecontrollerdb.txt` next to the app is also read), with the usual A B X Y L R Start order as the fallback for an unmapped pad and the keyboard as another fallback. Battery comes from /sys/class/power_supply. An optional `device.json` in the data folder overrides per device: `name`, `swap_ab` (Nintendo-style layouts), `width`, `height`, `scan_seconds`, `poll_seconds`. It sleeps in SDL_WaitEventTimeout between jobs.
- Verified on the Mac at 720 x 480: draws and fits (screenshot). Not yet built for a handheld: the device needs a glibc aarch64 binary that links the device's own SDL2, which means a Debian or Ubuntu arm64 build container (needs a download, permission asked). The old static musl `gss` CLI package in dist/knulli stays as a fallback.
- Research: no source online gives the display or input stack of the RG34XXSP on Knulli or the Insaniquarium port's save path; SDL2 sidesteps the first, and the app's folder picker plus a recipe path guess covers the second. The probe script is still the way to learn the save path.
- **Design written (2026-10-26):** background sysmodule and Tesla overlay in SYSMODULE.md.
