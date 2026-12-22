# Switch client: current status

An unofficial, experimental [Carryover](https://github.com/akfaiz/carryover) client for the Nintendo Switch (homebrew: an app, a background job and an Ultrahand overlay). It reimplements Carryover's cloud layout in C++ (Go does not run on the console) and is checked against Carryover's own Go engine, see `UPSTREAM.md`. Everything here comes from one console and one owner, running Atmosphère.

This page is the current state. `REQUIREMENTS.md` and `STATUS.md` are dated logs and say what was true on the day they were written.

- **Last updated:** 2026-12-22.
- **Build on the console:** 2026-12-20, `main` as of `6df3fe8` plus one input guard not yet committed.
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
| Updating the app, job and overlay over FTP, with checksums | 2026-12-20 | Close the app first, or its file is busy. |
| Stopping and starting the job from the Ultrahand sysmodules page | 2026-12-20 | Loads a newly copied build without restarting the console. |
| Play from the app: a homebrew program by its `.nro` (reVC, the Vice City port), then back to the app when it quits | 2026-12-20 | |
| reVC's save folder uploaded to Drive | 2026-12-20 | |
| After reVC quits, the app opens on "Saving to Drive", and nothing uploads while it is still being played | 2026-12-21 | New in this build. Owner's report from playing; the console logs have not been read to confirm it. |

## Not tried on a console yet

| What | State |
|---|---|
| Writing a newer cloud save into Stardew's real save data (Drive to console) | Built and tested against a simulated console and strict libnx stand-in. The job only uploads real save data until the app has done one download itself ("earned trust"). Not seen on hardware in Carryover's layout. |
| Reading a cloud folder that Carryover 0.8+ stored compressed (zstd) | Reader tested against Carryover's files; no compressed folder has been downloaded on the console. |
| Restore an older save from Drive backups | Core-tested; not tried on the console. |
| Add a game: "From the Switch menu" (installed titles), "A homebrew program", "A game file in an emulator" | Built and tested with a fake console. The homebrew program picker has been used on the console; no finished add is recorded for any of the three. |
| Play from the app: homebrew by its HOME shortcut, retail title by title id | Built; not tried. |
| Quitting a homebrew game from the HOME menu instead of its own exit | Tested off-device; no separate result from the console. |
| File lists sorted ignoring case, and pickers listing matching files before folders | On the console since 2026-12-20; no result recorded. |
| Trash, Devices (Forget, "This is me"), Save locations (several folders per game), keyboard symbols page | On the console since this build; no results recorded. |
| Starting the app from a HOME-menu shortcut, then Play | Unknown whether the console allows it. |
| More than one user profile with save data | Tried with one profile only. |
| Switch titles other than Stardew and homebrew ports (retail saves in general) | Not tried. |

## Known problems and limits

| What | Notes |
|---|---|
| A homebrew game quit to the loader menu, not back to the app | The save waits until the loader closes or the app is opened. Another homebrew program run meanwhile keeps the session open. |
| Less free memory with the job running | About 3 MB free instead of about 6, shown in red (owner's observation). |
| First check after opening the app was slow once (about 80 s, 2026-11-28) | Seen with an older build; a per-step timing line was added to find the cause, and has not been read on a console since. |
| Job memory is small (2 MiB heap) | Files are streamed, never held whole. A 3.4 MB Stardew farm syncs fine. Larger saves are untested. The job's own peak seen in its log is about 1.1 MB. |
| Retail games cannot return to the app when they close | A console limit, not ours; the job finishes the sync from the background instead. |
| The overlay needs Ultrahand (Tesla) | |
| Not a replacement for Carryover's apps | No desktop or Android client here; the console client follows `PARITY.md`. |

## How this gets re-checked

Off-device: `sh tools/check-all.sh` (core, UI, virtual Switch with a strict libnx stand-in, cross-compile) and the Carryover referee `tools/upstream-check.sh`, which CI runs on every push. On the console: the steps in `HARDWARE_VISIT.md` and `DEVICE_CHECKLIST.md`. When a row here changes, the date next to it changes with it.
