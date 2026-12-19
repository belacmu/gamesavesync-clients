# Switch client: current status

An unofficial, experimental [Carryover](https://github.com/akfaiz/carryover) client for the Nintendo Switch (homebrew: an app, a background job and an Ultrahand overlay). It reimplements Carryover's cloud layout in C++ (Go does not run on the console) and is checked against Carryover's own Go engine, see `UPSTREAM.md`. Everything here comes from one console and one owner, running Atmosphère.

This page is the current state. `REQUIREMENTS.md` and `STATUS.md` are dated logs and say what was true on the day they were written.

- **Last updated:** 2026-12-19.
- **Build on the console:** 2026-12-13 (Carryover 0.8.2 catch-up, compressed cloud saves, Vice City recipe). The `main` branch is ahead of it, see "Newer than the console build".
- **Carryover version checked against:** v0.8.2 (`44597c5`).

## Works on a console (seen on the real Switch)

| What | Last seen | Notes |
|---|---|---|
| App starts from the homebrew menu, library, game pages, settings | 2026-12-13 | |
| Google sign-in by copying Carryover's `rclone.conf` to the SD card | 2026-11-28 | Carryover's login and sync folder are reused. The app's own device-code sign-in only sees files it made itself, so it cannot share Carryover's folder. |
| Join a game another device already has (by name), first-sync conflict choice, losing save kept as a Drive backup | 2026-11-28 | Tried with Insaniquarium (two devices, one game). |
| Homebrew port with its save in a folder on the SD card: upload and download by the background job | 2026-11-28 | Tried with Insaniquarium. |
| Stardew Valley's real save data: mounted, read and uploaded as the PC's plain XML (converted on the console) | 2026-11-28 | Save data is only read and uploaded, see "Not tried" for the other direction. |
| Background job: starts after boot, waits for HOME, reaches Google over TLS, finds both games in sync | 2026-11-28 | |
| Upload after a game closes: job notices the game ended and saves it | 2026-11-29 | A 17 s Stardew session was on Drive 9 s after the game closed. |
| Restart in the middle of a sync is not mistaken for a crash | 2026-11-29 | |
| Overlay opens and shows the job's state | 2026-11 | |
| Updating the app, job and overlay over FTP, with checksums | 2026-12-13 | The job needs a console restart to load a new build. |

## Not tried on a console yet

| What | State |
|---|---|
| Writing a newer cloud save into Stardew's real save data (Drive to console) | Built and tested against a simulated console and strict libnx stand-in. The job only uploads real save data until the app has done one download itself ("earned trust"). Not seen on hardware in Carryover's layout. |
| Reading a cloud folder that Carryover 0.8+ stored compressed (zstd) | Reader tested against Carryover's files; no compressed folder has been downloaded on the console. |
| Restore an older save from Drive backups | Core-tested; not tried on the console. |
| Add a game: "From the Switch menu" (installed titles), "A homebrew program", "A game file in an emulator" | Built and tested with a fake console; no results recorded from a real console. |
| Play from the app (homebrew by its HOME shortcut or `.nro`, retail title by title id) | Built; not tried. |
| Coming back to the app after a game closes (through a Sphaira shortcut) | Reasoned from the loader sources only. |
| Starting the app from a HOME-menu shortcut, then Play | Unknown whether the console allows it. |
| Starting and stopping the job from the Ultrahand sysmodules list (`toolbox.json`) | Not tried. |
| More than one user profile with save data | Tried with one profile only. |
| Switch titles other than Stardew and homebrew ports (retail saves in general) | Not tried. |

## Known problems and limits

| What | Notes |
|---|---|
| Console build is older than `main` | See below. |
| First check after opening the app was slow once (about 80 s, 2026-11-28) | Seen with an older build; a per-step timing line was added to find the cause, and has not been read on a console since. |
| Job memory is small (2 MiB heap) | Files are streamed, never held whole. A 3.4 MB Stardew farm syncs fine. Larger saves are untested. |
| Retail games cannot return to the app when they close | A console limit, not ours; the job finishes the sync from the background instead. |
| The overlay needs Ultrahand (Tesla) | |
| Not a replacement for Carryover's apps | No desktop or Android client here; the console client follows `PARITY.md`. |

### Newer than the console build

These are on `main` and tested off-device, but not on the console: Trash (delete from the library, restore, leftovers), Devices (Forget, "This is me"), Save locations (names, filters, several folders per game synced), the keyboard symbols page, and reading a newer-than-known library catalog without ever writing it. Until the console is updated it shows none of them. The console build refuses a library catalog newer than version 3 outright; `main` reads such a catalog and never writes it, as Carryover asks.

## How this gets re-checked

Off-device: `sh tools/check-all.sh` (core, UI, virtual Switch with a strict libnx stand-in, cross-compile) and the Carryover referee `tools/upstream-check.sh`, which CI runs on every push. On the console: the steps in `HARDWARE_VISIT.md` and `DEVICE_CHECKLIST.md`. When a row here changes, the date next to it changes with it.
