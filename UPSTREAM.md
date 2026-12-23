# Keeping in step with Carryover

**Scope (2026-11-27):** GameSaveSync is a *version of Carryover (github.com/akfaiz/carryover) for handhelds and the Switch*. Carryover's own apps are the desktop and Android versions; we do not build those. What we build is the part Carryover cannot: clients that run on a Switch (C++ on libnx, a 2 MiB background job) and on a NextUI handheld, speaking Carryover's cloud layout and shared game list, plus what only a console or handheld needs (the console's own save data, converting a Switch save to the PC's form, controller screens, the menu-edge trigger). Everything is built so that following upstream costs as little as possible.

**Pinned to:** upstream v0.8.2, commit `44597c5` (checked 2026-12-07; previously `0eebda6`), GPL-3.0. All referee tests pass against it, compressed cloud folders included. 0.8.2 changed nothing in the cloud layout (new per-device setting `safetyCopies` in Carryover's own settings.json, device pages and wording). Our code is written from the documented format and observed behaviour; no upstream source is copied, and none should be (that would make our programs GPL-3 as well).

**Compressed cloud saves (done 2026-12-04).** Since v0.8.0 Carryover writes each cloud file as `<name>.zst` (manifest `format` 1, `storedSize` per file); size and SHA-256 stay those of the plain file. Ours: `core/src/zstd.cpp` is our own decoder (RFC 8878; no library: their compressor uses an 8 MiB window for saves past a few hundred KB and the Switch job has 2 MiB, so only recent output is held in memory, `FileAccess::unpack_memory`, and older output is read back from a scratch file on the card; job 256 KiB, everything else 8 MiB). We write into a compressed folder as zstd frames of uncompressed blocks (valid, just not smaller) so a folder is never half one form; a folder we create or that is raw stays raw (their next push compresses it). Backups hold plain files. A format above 1 is refused. Checked: `make zstddiff` (against the real library, 61,000+ cases incl. damaged input under sanitizers), core tests with real zstd vectors, `zstd_interop_test.go` with their engine (tight memory, uploads, conflict, restores both ways, 40 random turns), a compressed Switch-format farm (peak 474 KiB). Not yet tried on a real Switch or handheld.

## The referee
Carryover's real Go engine is the oracle. Eight Go tests live in `core/tools/carryover/` (plus `fixtures/generate_fixtures_test.go`, which writes the shared fixture cases: see `fixtures/README.md`) and are copied into an upstream checkout to run (they need Go, and `go` downloads upstream's modules; they run upstream's code, so read what changed first):

| Test | What it proves |
|---|---|
| `interop_test.go` | Their sync engine and our port take turns on one folder: pushes, pulls, deletes, conflicts, pinned backups (their zip reader opens ours), locks |
| `library_interop_test.go` | Their library store accepts our registrations: found not duplicated, other devices untouched, rename survives, emulator profiles, moving between groups |
| `launch_interop_test.go` | Our command-line splitting gives exactly Carryover's `launcher.SplitArgs` words (425 strings, errors included); the launch settings we write into library.json (game and emulator entries for our device) are read back by their library store with the PC's entries untouched |
| `rclone_interop_test.go` | Their rclone reads the same rclone.conf we read the Google login from: which remotes are Drive, token, client, scope, root folder, in a hand-written file and in the one rclone itself writes |
| `restore_interop_test.go` | Restoring from backups both ways: we read the backups their engine writes (deflated zip files with data descriptors) and restore from one; their engine accepts the cloud we leave (every hash checked) and restores from the backup we made of the cloud before replacing it |
| `switch_format_interop_test.go` | A Switch-format device (zlib saves, converted at the edge by our real Stardew recipe) and their PC engine share one save |
| `zstd_interop_test.go` | Compressed folders: their engine writes zstd, our core unpacks it (also in the Switch job's little memory) and uploads into the folder; every object is `.zst` with the listed stored size; conflict, backups and restores both ways; 40 random turns |
| `fixtures/generate_fixtures_test.go` | The shared fixture cases (`fixtures/cases/`): cloud folders written by their engine and library store, with expectations read back by their code. Our core reads every case (`core/tests/test_fixtures.cpp`): the current save and its hashes, the compressed form, every kind of backup and what each zip holds, the lock and when it stops counting, first-sync decisions, the library at versions 2, 3 and a made-up 4 |
| `differential_test.go` | **400 random stories of 16 steps** (writes, deletes, syncs, either choice in a conflict): in one universe both devices are their engine, in the other device Y is our port; every decision, every file on both devices and the cloud's whole file set must match at every step. 0 disagreements at pin. Breaking one decision rule in the port makes it fail |
| `cli_interop_test.go` | **Carryover's command line** (`carryover sync` and `sync --dry-run`, run in-process from its `main` package) against our port, 60 random stories: Carryover's `--dry-run` must say what its sync then does, and what our plan says before we act; afterwards both universes must hold the same files and the same cloud manifest. Checks the layer a user really goes through (library lookup, job and slots, dry-run wording, exit codes), not only the engine. Breaking the port's plan makes it fail |

`sh tools/upstream-check.sh` shows what changed upstream in the paths we follow, and with `RUN=1` rebuilds the driver and runs all of them.

## Which of our files follows which upstream files
| Ours | Follows (upstream) | Notes |
|---|---|---|
| `core/src/carryover.cpp` | `internal/cloudsync/syncer/{decide,delta,manifest,engine,backup,safety,locallock}.go` | decision table, push/pull order, manifest and lock formats, backup zip names, 12 h lock staleness. Streaming and staging are ours |
| `core/src/zstd.cpp` | `internal/cloudsync/syncer/compress.go` (the form of compressed cloud files) | our own decoder from RFC 8878 and a store-only writer; upstream uses klauspost/compress |
| `core/src/carryover_library.cpp` | `internal/library/{library,shared,devices}.go` | a guest's edits only: games, slots, emulator profiles, device entries; the merge rule (`updatedAt`) is the one thing that must match |
| `ui/src/covers.cpp`, `cover_delta` in `core/src/carryover_library.cpp` | `internal/core/covers.go`, `DropImages` in `internal/core/delete.go` | which pictures are copied which way |
| `ui/src/grid_art.cpp`, `ui/src/screens_cover.cpp` | `internal/stores/steamgrid/steamgrid.go`, `ui/pages/editor/artwork.go`, `ui/flows/gridkey.go` | the SteamGridDB requests and the picker |
| `core/src/sync_carryover.cpp`, `ui/src/carryover_ui.cpp` | `internal/core/profile.go` (`SyncKey`, `CloudKey`) | which cloud folder a profile uses |
| `core/src/drive.cpp` | `internal/cloudsync/cloud` (rclone) | different mechanism (Drive API directly), same files. The login is theirs when their `rclone.conf` is copied to the device |
| `core/src/rclone.cpp`, `ui/src/services.cpp` | `internal/cloudsync/cloud/config.go` (the config format), `internal/app/appdir/appdir.go` (`settings.json`: `remote`, `remoteRoot`; default folder "Carryover") | reads the Drive remotes of an rclone.conf and which remote and folder Carryover uses; rclone's shared client id and secret (published in rclone's `backend/drive/drive.go`) are used when a remote has none |
| `recipes/gamedb/games.tsv`, `tools/build-gamedb.py`, `core/src/gamedb.cpp` | `internal/saves/ludusavi/index.json.gz` (Ludusavi manifest, MIT) | game names, Steam ids and Linux/all-OS save-path templates; `upstream-check.sh` says whether a rebuild would change the file |
| `core/src/launch.cpp`, `ui/src/play.cpp`, `ui/src/screens_sync.cpp` (the Play flow), `shells/linux-sdl/gamerun.hpp` | `internal/launcher/launcher.go` (`SplitArgs`, `Run`, `waitForProcess`), `internal/core/session.go` (`Play`, `beginPlay`, `StartSession`, `EndSession`, `launchSpec`, `emulatorSpec`) | the launch settings (library.json device entries), the pull, lock, play, push, release order, the marker that lets another program finish a session, the "start by the system, end by someone else" split (our Switch is their Android) |
| not ported yet | `syncer/backup.go` restore | restoring from backups |

## Keeping up: what each Carryover release owes the Switch and the handheld
**The routine** (each release, or weekly): `sh tools/upstream-check.sh` prints Carryover's CHANGELOG since the version we follow, the commits and files in the paths we follow, and whether its game database changed (`UPDATE_DB=1` takes it). Then `RUN=1 sh tools/upstream-check.sh` runs the eight referee tests against the new version. For every changelog line ask: does this change the cloud's format, the library, or a decision (sync, conflict, backup)? That is a must. Does it change what a player sees or can set? That is a "parity" item for the table below, decided by the owner. A fix to a bug our code could also have: look for the same bug. Pure desktop or Android wording: skip, and say so. Then move the pin (here and in the script) and run `tools/check-all.sh`.

**Caught up so far (from 0.7.0 to 0.8.2):**
| Carryover | Us |
|---|---|
| 0.7.0 reads compressed saves; 0.8.0 writes them | done 2026-12-04: own low-memory decoder, uploads keep a folder's form (see above) |
| 0.8.0 prunes old backups only after a sync works (a sync that kept failing ate them) | done 2026-12-07: pruning moved to after the upload or restore worked; test with injected failures |
| (found with that test) an upload cut short leaves a file the manifest does not describe, and every later upload that needs a backup refused to run | done 2026-12-07: a backup lists the files as they really are in the cloud |
| 0.8.0 keeping this device's saves in a conflict always backs up the cloud's | already so: the losing side is pinned (`pinBackup`) |
| 0.8.0 dialogs that replace something start on the safe button | already so (conflict prompt starts on the safe answer) |
| 0.8.2 "Copies of saves kept on this device" (1 to 100, default 5) | done 2026-12-07: a second Settings row in the Carryover layout (`safety_copies`); the cloud backup count is still Carryover's shared setting unless the player sets one on the device |
| game database 21,440 games | done 2026-12-07 (+93, -8 renamed) |

**Not caught up yet:**
| Carryover | Us |
|---|---|
| 0.8.2 a Devices page: this device's name and id, the other devices, "This is me", "Forget" (with a warning if a device was active in the last 30 days) | nothing like it: the "Other devices" card on our UI list. Needs the owner's say on what a console should offer |
| 0.7.0 a save suggestion never fills a save location another device uses for other files; a suggestion fills the location whose folder has the same name on your other devices | since 2026-12-13 Add game shows the other devices' folders and offers same-named folders here first; still to check: how it picks a slot for a game that has several |
| 0.8.2 a game whose save folder is not set on this device starts anyway, without syncing | to check against Play (ours asks for the folder first) |
| translations (Spanish, Brazilian Portuguese, Indonesian) | skipped: our screens are English only |
| desktop and Android wording and layout, Steam and Proton, taskbar badge, animations | not applicable |

## What we do differently on purpose (each has a test; none changes the cloud's format)
1. **An empty device never replaces the cloud**: "keep this device's saves" with no files here is refused (their engine would push the emptiness).
2. **A backup of the cloud copy before every overwrite** (theirs is off by default); the losing side of a conflict is pinned.
3. **Conversion at the edge** (`Slot::to_cloud/from_cloud`): the cloud always holds the PC form; a Switch converts on its side. Upstream has no conversions.
4. **Everything streams**, and a pull stages and checks before touching the save (a Switch job has 2 MiB).
5. **The recipe's own filters hold on top of the slot's**, so a settings file the recipe leaves out stays out.
6. **Our device's state file** carries a `gss_signature` (a cheap "did anything change" check); it is ours alone and no Carryover client reads it.
7. **Library edits re-read before writing** and start over if another device wrote in between (theirs write blindly).
8. **A console is an emulator profile** only when its game has no PC version to share with; the group rule and the profile naming are ours.

## Rules that keep following upstream cheap
- Never add a field or file to the cloud that upstream does not have. Our extras live on the device.
- A catalog or manifest newer than we understand is refused, not rewritten (`LIBRARY_VERSION_KNOWN`).
- Every intentional difference above stays small, listed, and tested. A new one is added to this list in the same change.
- When upstream moves: run `sh tools/upstream-check.sh`, read the changed files against the table, run with `RUN=1`, fix what the referee flags, bump the pin here.
- Open question for the maintainer: is the cloud layout meant to be stable, and would they publish it as a spec with test vectors? (That would let the port be checked without Go.)
