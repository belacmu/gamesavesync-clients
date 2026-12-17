# GameSaveSync design (draft, 2026-10-21)

Goal: play anywhere, and the latest save is ready for you. This file is the plan for the whole application. `REQUIREMENTS.md` keeps the running list of decisions and the status of the prototypes. Nothing below should be built for the Switch until the open questions for the current version are answered.

## Target platforms (decided 2026-10-21)

Eventually: Nintendo Switch, Windows, Mac and Linux PCs, Steam Deck, Android, iPhone, and small Linux handhelds such as the Anbernic ones (muOS, Knulli, ArkOS). v1 only ships Switch and Mac, but nothing in the shared core may rule the others out. Platform limits that no language can fix: Android and iOS apps are sandboxed and normally cannot read another app's save folder, so those platforms only work for games that expose their saves (shared storage, the Files app).

## Principle: assist, don't forbid

The app is a supporting role. It suggests, warns and explains, and it makes every action undoable, instead of saying "no, you can't". Hard stops are kept only where continuing could damage something outside the user's own save (for example a path that escapes the chosen folder). Everything else is a warning the user can override. Because every overwrite is preceded by a backup and every upload is a restorable version, a wrong choice costs one tap to undo, which is what lets the rest stay soft.

## Version 1 scope (decided)

- **Games:** homebrew games and ports whose saves are plain files in a folder (for example `/switch/insaniquarium/userdata/`), **plus Stardew Valley** (added 2026-10-24). Stardew on the Switch is a real title, not homebrew, so v1 now needs one real-title save-data adapter on the Switch (see "Stardew Valley in v1" below). Other real Switch titles stay out until after v1.
- **Sync unit:** the whole save folder per game. Syncing single save slots (for example one Stardew farm) is out until much later.
- **Sync trigger:** manual, from inside the app. No background process in v1.
- **Storage:** Google Drive, kept behind a swappable interface (Cloudflare Worker with R2 is the fallback).
- **Must have in v1:** choose a game, link it, sync, resolve a conflict, roll back to an older version, basic settings.
- **Settings files are not synced** by default.
- **No transformations in v1.** Homebrew ports are built to run on several platforms, so their saves are copied as they are (decided 2026-10-21). The recipe format keeps a place for transforms, and the app does not implement them yet.
- **Keep an eye on:** saves that also hold device-specific settings (controls, resolution, file paths). Syncing such a save would carry one device's settings to another. If it turns up, the natural fix is a `preserve` step in the transform list: after downloading, restore named keys or byte ranges from the local copy. Until then, recipes record it in `notes`, and the "did the game load it?" check after a sync will show when something is off.

## Later (tracked, not in v1)

1. Real Switch titles: mount save data by title ID and user profile (needs save-data mounting, game must be closed).
2. Background syncing on the Switch (sysmodule or Ultrahand overlay with a "sync now" button; probably "upload when a game closes").
3. Per-slot syncing for games with several saves.
4. Community recipes with voting (see below).
5. Smart conflict hints: guess which save "went further" (see below).
6. More clients: Windows, Linux, iPhone and Android where the platform allows it.
7. Optional per-game settings sync.
8. Recipe "describe" rules, so prompts can show a profile name or progress instead of only a timestamp.

## Core idea: one shared core

All universal logic lives in one core library, written once, used by every client:

- recipe parsing and safety checks
- scanning and hashing a save folder, the fingerprint
- the Drive layout (`latest.json`, `versions/`, `protected.json`)
- the sync decision (upload, download, in sync, conflict), per-device pruning, protected conflict versions, rollback
- a storage interface (Drive now, anything later) and a file-system interface

Each platform adds only a thin shell: how to show a screen or prompt, where files live, how to sign in. This replaces today's two copies of the logic (Python on the Mac, C++ on the Switch).

**Decided 2026-10-21:**

- **Language:** C++17 with a small plain-C interface, so every platform can call it (Switch toolchain, desktop, Android NDK, iOS through Swift or Objective-C++, small Linux handhelds).
- **No I/O inside the core.** The core holds only the rules. Each platform supplies four adapters: file access, HTTP (libcurl everywhere is the default), token storage, and the screen or prompt. That keeps the core testable on a desktop against a fake Drive, and a new platform costs adapters, not a rewrite.
- **Reusable everywhere is the requirement.** Anything universal goes in the core; anything platform specific goes in that platform's shell.
- **License:** the core is permissive (MIT or Apache-2.0, to be picked) so that every platform stays possible, including an iPhone app (the App Store's terms are widely reported to clash with GPL; confirm before relying on that). No JKSV-derived (GPLv3) code goes in the core. The Google Drive client is small (device-code sign-in plus about six calls) and gets written fresh, with JKSV only as a reference.
- **Prototypes:** the Python tool and the JKSV-based Switch app stay as throwaway prototypes and reference for tests. The final Switch shell may still use GPL pieces where it needs them; it links the permissive core.
- **Desktop first client:** a command-line tool. GUI shells (and Steam Deck, Android, iPhone, handheld shells) come later.
- **Limits no language fixes:** Android and iOS apps cannot normally read another app's saves; those platforms come last and only for games that expose their saves.

## Core structure (sketch, 2026-10-24)

The core is a set of small modules with no platform code. Everything it needs from the outside comes through four adapters.

### Modules

| module | job |
|---|---|
| **Recipe** | parse a recipe, resolve where a game's save root is on this device (user override, then the first existing suggestion, then ask) |
| **Snapshot** | list a save root through the file adapter, apply include and exclude patterns, hash each file, produce the fingerprint (own SHA-256, no dependency) |
| **Layout** | read and write the Drive layout: `games.json`, `latest.json`, `versions/`, `protected.json`, manifests |
| **Engine** | a pure function: given the local snapshot, this device's last-synced fingerprint and `latest.json`, decide one of: not linked, in sync, upload, download, first sync, conflict |
| **Operations** | carry out a decision: push, pull (with backup and hash check, atomic replace), resolve a conflict, prune, list versions, restore |
| **Storage backend** | the cloud interface (list, read, write, delete); Google Drive first (device sign-in plus about six calls), others later |
| **State and config** | this device's name, game links and path overrides, last-synced fingerprints, versions to keep; stored as small JSON in the app's data folder |
| **Events** | a stream of plain messages and progress that the shell shows however it likes |

### The four adapters

1. **File access.** List a root (name, size, modified time), read, write atomically (temp file then replace), remove, make folders. A root is just a place that behaves like a folder. On the Switch there are two providers behind this one interface: an SD-card folder, and a mounted save-data root for a real title.
2. **HTTP.** One request in, status, headers and body out, with streaming for large files; TLS belongs to the platform (libcurl on most, the system stack on iOS if preferred).
3. **Secret store.** Get and set a few small secrets (the sign-in refresh token, the client file). Keychain, credential manager, a file on the SD card, and so on.
4. **User interface.** Messages and progress, plus the questions only a person can answer: pick a game, link or new, pick a folder, confirm a preview, choose a conflict outcome (local, cloud, skip).

A clock for timestamps comes in the same way.

### Resumable, not blocking

The engine does not stop and wait for an answer. It returns "I need a decision: conflict, here are both sides", the shell asks, and the core continues with the answer. That suits a Switch console loop, a desktop command line, and the async screens of Android and iOS alike. A dry run is the same flow stopped before any change: it returns the plan (the actions it would take) so the user can see a preview.

### The plain-C interface

A handful of calls on opaque handles: create a core with its adapters, plan a sync for a game, run a plan, answer a pending question, list versions, restore a version. Every platform calls these, whatever language it is written in.

### Testing

All the sync scenarios already tried in the Python prototype (two devices, pruning, conflicts, restore) become tests that run on a desktop with an in-memory file adapter and a fake cloud. Only each shell's adapters need real hardware.

## Stardew Valley in v1 (2026-10-24)

What we know, and what we still need to see:

- **Mac and PC suggestions:** Stardew keeps one folder per farm, named like `FarmName_123456789`, under a `Saves` folder: `~/.config/StardewValley/Saves` on Linux, Steam Deck and (per community pages) Mac, and `%appdata%\StardewValley\Saves` on Windows. The Mac path conflicts between sources and **has not been confirmed on this machine**: Steam's Stardew is installed here, but there are no saves yet, so nothing exists to check against. They are suggestions in the recipe, to be confirmed by the user.
- **Sync unit:** the whole `Saves` folder, per the v1 decision, so all farms travel together. Changing farm A on one device and farm B on another will show as a conflict. Per-slot sync stays a later feature.
- **Settings stay out:** the game's preferences live outside `Saves`, so they are not touched.
- **A known community route works without conversion:** per the GBAtemp thread you tested, putting a PC save into the Switch's save data through a save manager worked. So the Switch files are the same files; v1 needs no transform.
- **Switch side is the new piece.** Stardew on the Switch is a real title. Its save data is not on the SD card; it lives in protected storage tied to the title and the Switch user profile. Reading it needs a custom-firmware homebrew app to mount that save (what JKSV and Checkpoint do), with the game fully closed, and the write must be committed. The core does not change. The Switch shell gets a second file-access provider ("save-data mount") and a way to pick the title and the user. Needs: the title's ID (to be read from the console, not hard-coded), which profile, and a look at the real layout inside the mount (the first step is a JKSV dump, to be compared with the Mac).
- **Interim bridge:** until that adapter exists, a JKSV dump folder on the SD card can be treated as an ordinary SD folder, so the sync works with a manual dump and restore step in JKSV around it.
- **Warnings, not refusals:** the Switch version of Stardew can be older than the PC one, and a newer save may not load (the 1.6 item changes were reported as a risk); a Mac save made with SMAPI mods carries data the Switch cannot use.

Open: whether to go straight to the save-data adapter or use the bridge first; the title ID and the layout of a real Switch dump; the real Mac layout once a farm exists.

## Games and linking (decided)

- Every game that is synced has one **game ID** and one folder on Drive.
- Whenever the user picks a game on any device, they choose: **a new game** (not synced yet), or **link to a game that is already synced**. The device remembers its local path against that game ID. This works the same on every platform, and any number of devices of any kind can link to the same game.
- Needs a small index on Drive (`SaveSync/games.json`) that maps game IDs to display names, so the link list shows readable names.
- Guard against linking the wrong game: show the last sync (date, device, file count) before confirming.

## Words we use (decided 2026-11-29; the words are Carryover's, because this app is Carryover for the Switch and handhelds)

Carryover's own words are used wherever it has one (checked in its 0.6.0 app, 2026-11-29). We add a word only where Carryover has nothing for something only a console or handheld has.

| Word | Meaning |
|---|---|
| **Game** | One identity, the same on every device. It can start from the shared library, from what is installed or on the card of a device (the Switch's own list of titles, a port or a ROM on a handheld), or from a PC save already on Drive. The library is one door, not the only one. |
| **Save locations** | Carryover: "Where the game keeps its saves on this device. Each device sets its own path." A fact about the device, kept in the device's own config, never in a shipped file. |
| **Known save locations** | Carryover's name for the list it offers for a game (from its game database; the "Suggest" button). Ours come from the game database, the recipe, and the console's list of titles. They are offers: the person sets the location ("you still set the save locations"). |
| **Needs setup / Not set up on this device** | A game in the library that has no save location on this device yet. |
| **Folder exists, no saves** | Carryover's wording for a location whose folder is there but empty. |
| **Account save / Device save** | Carryover marks a known location as one or the other. A Switch user's save data is an account save. |
| **Recipe** | Ours, not Carryover's: a conversion only, what has to change between a device's form of a save and the PC's (Stardew on the Switch: zlib to XML). A game that needs no conversion needs no recipe. |
| **Config** | A game's own settings (controls, screen mode, file paths of this device). Config belongs to the device and is not synced; only saves travel. A save's include/exclude patterns are how a save folder keeps config out. |

Carryover has no "suggested" and "confirmed" states: a known location is offered, the person sets one, and that is the save location. We keep no such state either, and a play does not mark a location as seen working (decided 2026-11-29: Carryover has nothing like it, so we do not add it).

Consequences for the app: Add game asks where the save is (a person picks, with known locations offered); a recipe never decides a path alone; starting a game (launch command, process names) is device setup too, not conversion. The text of "Recipes" below that lists where saves live per platform, and launch data held in recipes, describes how the prototypes grew; where it differs from this table, this table wins, and the audit in STATUS.md lists what still has to move.

## Recipes (decided direction)

A recipe says, per game: its ID and display name, where its saves live on each platform, what to include or exclude, and which game versions it supports.

- **Guard rails (they warn and protect more than they block):** the app only touches the chosen save folder (paths that escape it are the one hard stop), it warns on an unusually large folder, it shows a preview of the first sync ("42 files, 1.2 MB") for the user to confirm, and it always backs up before overwriting.
- **Unknown games:** the user chooses a folder or files. Helper: snapshot the folder, let the user play and save, then show what changed so they can see which files are the saves.
- **Community maintained, with little or no manual management:** users submit recipes and give a thumbs up or down after using one; recipes rank by results. Votes only rank them; the guard rails above apply to every recipe. Rough route: start with recipes bundled in the app, then user submissions, then a small voting service. Ludusavi's open manifest can seed PC and Mac save locations.
- **Open:** where the list lives, how to stop vote spam, how a recipe says "this works on both platforms".

### Recipe format v1 (draft, simplified 2026-10-21)

A recipe answers only two questions, and is plain data (JSON), never code:

1. **Where are the files?** Suggested locations per platform. Suggestions only.
2. **Do they need changing on the way?** An optional list of simple edits to apply when a save moves from one location to another. Most games need none, and say nothing.

```
{
  "schema": 1,
  "id": "insaniquarium",
  "name": "Insaniquarium Deluxe",
  "links": { "steam": 3320 },
  "locations": [
    { "id": "switch-nx", "platform": "switch", "app": "insaniquarium_nx",
      "paths": ["sdmc:/switch/insaniquarium/userdata"],        suggestions, tried in order
      "include": ["*.dat"], "exclude": [],                      relative to the save root
      "version": "1.0.0" },                                      informational
    { "id": "mac-portable", "platform": "mac", "app": "Insaniquarium Portable",
      "paths": ["~/Library/Application Support/InsaniquariumPortable/userdata"],
      "include": ["*.dat"], "exclude": [], "version": "0.5" }
  ],
  "transforms": [],                  optional, see below
  "notes": "Switch port userdata loaded on the Mac port, tested by hand."
}
```

- **No format labels and no refusals.** Any two locations of a game can be linked. If a recipe has no transform for a pair, the files are copied as they are.
- **Versions are informational.** The recipe says which version it was tested with. If the app can tell the user is on a different one, it warns ("tested with 0.5, you have 0.7"), and the user decides.
- **Unknown games:** the user picks a folder; the app makes a local recipe with the same shape, marked as made on this device, and shows the first-sync preview.

#### Transformations (optional, per direction)

A transform belongs to a pair of locations and a direction (`from` to `to`). It is a short list of declarative steps, applied by the receiving device after it downloads:

| step | what it does | example |
|---|---|---|
| `rename` | renames files by a pattern | `save.sav` to `SaveGame.dat` |
| `text_replace` | replaces text, or sets a key, in a text, XML, JSON or INI file | change a version tag, swap an account ID |
| `patch_bytes` | overwrites bytes at an offset | fix a header field |
| `preserve` | keeps named keys or byte ranges from the local copy when the download replaces the file (planned) | keep this device's controls |
| `named` | runs a built-in fixer the app ships, by name | recompute a checksum, convert a container |

- **Recipes carry no code.** Anything the steps above cannot express is a named fixer inside the app's open-source code. A recipe asks for it by name, and a contribution adds new ones.
- **Drive keeps the original.** Each version on Drive is exactly what the source device had, together with the id of the source location in its manifest. Conversion happens on the device that receives it, so nothing is ever lost, and the same version can feed a different platform later with a different transform.
- **Reversibility is stated.** A transform says whether it can be undone. For a one-way transform, the app tells the user that the original stays in Drive's versions.
- Default when nothing is declared: straight copy.

#### Things the app helps with (not forbids)

- **Wrong or missing location:** several suggestions, a confirm step, or the user picks a folder.
- **Different version:** a warning with the versions it knows about.
- **Game still running or suspended:** a reminder to close it fully first.
- **Doubt about a result:** after a sync, "did the game load it?" If not, one tap rolls the save back and records that the recipe pair may not work.
- **Which files are settings:** settings stay out by default, and the user can say which files they are.
- **Conflict:** the user picks the active save, the other is kept.

### Per-device overrides (decided)

- Every recipe path is only a **suggestion**. Each device has its own local config that can override where a game's save root is, by picking a folder (or files) explicitly. The override stores one path per game on that device. Include and exclude patterns are relative to the chosen root, so they keep working.
- Order of use: the user's override, then the first existing candidate from the recipe (confirmed once by the user), then "ask the user".
- Overrides are local to the device and never change the community recipe. Optionally they could be remembered on Drive as a device profile later.
- The guard rails apply to overrides too: a strong warning and a confirm for a very broad choice (the home folder, a drive root), a size warning, and the first-sync preview.

### Community maintenance (proposal, replaces "vote on a recipe")

The aim is a list that needs almost nobody to manage it.

1. **Do not start from nothing.** PC and Mac save locations for thousands of games already exist in Ludusavi's open manifest (maintained by the PCGamingWiki community). The app imports those as suggested locations. What the community adds is the part nobody has: console and homebrew locations, and which formats are interchangeable.
2. **Recipes live in a public repository as plain files.** A bot checks every submission automatically: the schema, the safety rules (own save folder only, no path tricks, size limits). A submission that passes is accepted as "unverified" with no human involved.
3. **Evidence instead of votes.** The most trustworthy signal is not a thumbs up; it is a real round trip. After a sync that moved a save between two locations, the app asks one question: "did the game load it correctly?" An answer, sent anonymously and only if the user opts in, counts as evidence for that pair of locations and that game version. A recipe pair becomes **verified** after a few independent confirmations, and gets **flagged** if failures come in.
4. **Trust tiers shown in the app:** verified, community (unverified), and local (made on this device). The lower the tier, the more the app explains and warns. It never refuses.
5. **Humans only for abuse.** A small revocation list can switch off a bad recipe quickly; nobody has to approve good ones.
6. **Integrity:** the published list is signed or checksummed by the repository bot, so a tampered copy is rejected.

Open: where the evidence is collected (a small service, or issues and reactions on the repository), and how independent confirmations are counted without accounts.

## Sync rules (built in the prototypes)

- Drive layout per game: `latest.json` points at the newest version; each upload is a folder `versions/<device>__<stamp>/` with the files and a manifest.
- Whatever device made the newest version, every other device downloads it.
- Each device keeps its last N versions (default 5, configurable). The version `latest.json` points at is never pruned.
- Fingerprint: SHA-256 of sorted `name<TAB>sha256<NEWLINE>` lines.
- **Conflict** (both sides changed since this device's last sync): the user picks which becomes active. The other is always kept on Drive and protected from pruning. With no answer, nothing changes.
- **Rollback and emergency:** list versions, restore any one as the active save for all devices. A backup of the local folder is made before any overwrite.
- Downloads are verified by hash before anything local is replaced.

## Smart conflict hints (later; to investigate)

Idea: when both sides changed, guess which one "went further", and suggest it without ever choosing automatically.

- **Three-way comparison.** The last version both sides shared is the common ancestor. Compare how far each side moved from it. To make this possible, each device's last-synced version must never be pruned (a design change to carry forward).
- **Per-game progress numbers.** A recipe could name a few values to read, like play time, day count, level or money, and the side with the larger forward progress wins the suggestion. This is the most reliable method, but needs a small reader per game.
- **Generic signals** with no per-game work are weak: file sizes, bytes changed, modification times (clocks are unreliable). Useful only as a tie-breaker.
- **Mergeable cases:** if one side only added entries to a list (for example high scores), that could be flagged as safe to combine.
- It stays a suggestion in the prompt ("this one looks further along: 12 more hours played").

## Everything else to plan

- **Switch app:** pick a game from known recipes whose folders exist on the SD card, or add one by hand; manual sync button; version list with restore; settings (Drive account, device name, versions to keep, per-game enable, settings sync opt-in, log).
- **Safety and failure:** games must be closed (a suspended game keeps old state); crash or sleep during a write; full Drive; offline; weekly sign-in expiry while the Google app is in Testing; atomic replace of local files.
- **Publishing:** the Google app needs a domain, home page and privacy policy before it can leave Testing; until then, personal use with weekly re-sign-in.
- **Testing:** with a single core, most logic can be tested on the Mac against a fake Drive; only the thin Switch shell needs hardware.

## Open questions for the next design step

1. Core module list and the four adapter interfaces (file access, HTTP, token storage, screen/prompt).
2. Recipe schema details: the shape is settled (locations, optional transforms, informational versions); field names, path shortcuts and the exact warnings still need writing down.
3. Where the community recipe list lives and how voting works.
4. Which settings the v1 Switch app needs, and the screen flow (game list, link or new, sync, versions).
5. Whether the sync unit really is the whole folder for all v1 games (it is for Insaniquarium).


## Update 2026-10-25: Stardew found, conversion built

A real Switch Stardew backup (JKSV, taken 2026-01-02, game version 1.6.15) showed the layout, and one surprise:

- **Layout:** one folder per farm, `Farm_ID/Farm_ID` (the save) and `Farm_ID/SaveGameInfo`. On the Switch the save root also holds `startup_preferences` (settings) and, in a JKSV backup, a JKSV marker file `.nx_save_meta.bin`. Neither is part of the save, so the recipe includes only files inside farm folders (`*/*`), which leaves both alone.
- **The surprise:** on the Switch the farm file is a **zlib stream** (header `78 9c`) of the same XML the PC writes as plain text (3.4 MB unpacked, 140 KB packed). `SaveGameInfo` is plain XML on both. So Stardew needs a conversion, the first real use of the transform steps.
- **Built:** transform steps `zlib_inflate` and `zlib_deflate`, applied by the device that receives a version, keyed by (source location, destination location). Drive keeps each version in the format of the device that made it, so nothing is lost and a later PC to Switch trip converts it back. Sync state now tracks two fingerprints, the local files and the cloud version they came from, so a converted copy is never mistaken for a change. Older state files keep working. Compression is a fifth adapter (zlib, which every platform has).
- **Tested** with the real file: Switch to PC gives an exactly-equal 3,434,546-byte XML, PC to Switch gives a zlib file that unpacks to the PC file, the Switch's settings are untouched, and both sides then report "in sync". Also tested in the arm64 Linux build.
- **Confirmed in the real game (2026-10-25):** Steam Stardew on the Mac (needs Rosetta 2; the Mac build is Intel-only) loaded the farm converted from the real Switch backup, and the user's save appeared and opened. **Not yet tested:** the way back, a PC save loading on the Switch through a JKSV restore.
- **Switch side is still the JKSV bridge:** JKSV must back up to a folder, not a zip, and name the backup `GameSaveSync` (recipe path `sdmc:/JKSV/Stardew Valley/GameSaveSync`). Flow: back up in JKSV, sync in GameSaveSync, then restore that backup in JKSV after a download. Note that a JKSV restore replaces the whole save with the backup's contents. The real save-data adapter (no JKSV step) is still to come.


## Change 2026-10-25: syncing is automatic

**Decision (user):** nobody should have to choose to sync. It happens by itself any time the application is open, and on the Mac it is continuous, without being wasteful with the battery. This replaces the earlier "manual sync only in v1" and the UI rule "it never syncs on its own".

What stays careful:

- **Uploads** of local changes happen automatically (they only add a version).
- **Downloads** happen automatically only when the files on this device have not changed since the last sync (so nothing of the user's is lost), after a backup, and, on desktops, only when the game is not running (a recipe can name the game's program; the app waits and says "waiting for the game to close").
- **Conflicts are never resolved automatically.** The app marks the game "Needs you", shows a notification where the shell can, and waits for the user's choice. The losing save is still always kept.
- **The first sync of a game** still shows the preview and asks before adding it, as now.
- **A pause switch** in Settings turns automatic syncing off (assist, don't force). A "Sync now" button stays for the impatient.

How it stays cheap:

- A **probe** that reads no file contents: the local side is a signature of the file names, sizes and modification times; the cloud side is the tiny `latest.json`. Only when either changed does the app hash files and do a real sync.
- **When it looks:** on start, when a save folder changes (desktop: checked every 15-30 seconds while on power, found changes are given a few quiet seconds to settle, so a game that is still writing is not caught half-way), and for the cloud every few minutes.
- **Battery:** on battery the checks are far less frequent; in Low Power Mode they pause. Timers allow slack so the machine can sleep. When the user has been idle for a long time the interval grows. While the lid is closed or the machine is asleep, nothing runs.
- **Switch and Linux handhelds:** sync on open, again every few minutes while the app is open (they cannot be a background service yet; that remains a later item).


## Switch background sync: sysmodule investigation (2026-10-26, research only, nothing built)

**Prior art found.** Two projects already run a resident sysmodule that backs up saves with no app open:
- **uNSS** (`makp0/uNSS`, a fork of prodeveloper0/uNSS): sysmodule title id `4200000000554E53`, started at boot through `boot2.flag` under `atmosphere/contents/`. Wakes every few minutes and checks whether any save changed (opens no socket if nothing did), and checks again right after a game closes. Never touches save data while a game runs. Never restores in the background (the user restores in the app). Skips saves of other user profiles. Writes a log to the SD card. Backend is the author's own server, not Drive. Tested on firmware 22.5.0, Atmosphere 1.11.2, three accounts, unattended.
- **SwitchSaveSync** (NspxMiguel, Google Drive): an optional sysmodule that backs a game's save up when the game is closed, on an 8 MiB heap. Marked new and under test. The repository page did not load when I tried, so details are unverified.

**The real risks, from uNSS's own measurements.** The system memory pool for sysmodules was about 232 MB with about 210 MB already used, and a module's heap is reserved when it loads. If the pool runs out, a system process (hid, am) can die. One extra resident module made homebrew launches panic (service manager out of sessions, error 2021-0003). There is no safe free-memory threshold to compute, so it varies per console and with other sysmodules. A boot loop is cured by deleting `boot2.flag` from the SD card. uNSS defends itself with a crash marker file, pausing after a crash during a backup, and disabling itself after a crash at startup or repeated system crashes.

**What this means for us.**
- It fits the design: the core is sans-I/O C++17, so a sysmodule is a second thin shell (SD files, save-data mount, HTTP) with no screen. It would read the same `config.json` and `state.json` as the app, upload automatically after a game closes, apply safe downloads only while the game is closed, and write a "needs your decision" marker for a conflict. The app then shows it. That matches "only resolutions are manual".
- Open question: HTTPS. libcurl with mbedtls is large for an 8 MiB heap; the console's own TLS service through libnx should be looked at first.
- Open question: the Drive change feed (one small call) suits a sysmodule well; it needs only a token, a JSON parser and a few KB of buffers if bundles are streamed.
- Open question: game-running detection (the process manager) and what to do if the game is launched mid-write (check just before each write, write quickly, commit once).
- Permission to read other titles' save data from a sysmodule needs the right filesystem access bits in its NPDM (Switchbrew lists a bit for save-data backup and a full-permission bit); to be confirmed against current Switchbrew pages when building.

**Recommended order.** 1) Keep the app-based auto sync (done: it syncs while the app is open). 2) Add "sync on launch and on exit" behaviour to the app so a normal session is covered without a sysmodule. 3) Build the sysmodule as an optional, off-by-default install with a kill switch and the crash markers above, after the real save-data adapter is proven on the console. Do not ship it before then.


## Switch background sync v2: triggers, overlay, memory (2026-10-26)

**What the user asked:** sync when going to the home menu (repeatable), triggerable by hand from the overlay menu, extremely low memory.

**Constraints found**
- Only one process can mount a given save data at a time (Switchbrew filesystem notes). A suspended game most likely still holds its save, so a title's real save data can only be synced once the game is closed, not at the moment HOME is pressed. SD-folder homebrew ports (Insaniquarium) have no such lock, so they can sync at HOME. Rule: sync at HOME for SD-folder games; for real titles sync as soon as the game process exits (a home press while suspended just queues it). Unconfirmed on hardware.
- The manual trigger fits a Tesla overlay (`.ovl` in `/switch/.overlays`) that asks the sysmodule to sync now, for example by writing a small request file the sysmodule watches or through a tiny IPC service. Overlay frameworks exist (libtesla, used by sys-clk; ovl-sysmodules toggles sysmodules); the exact libtesla to sysmodule IPC was not found online and needs the sys-clk source.
- HTTPS without libcurl and mbedtls: the console's own `ssl` service (NSS TLS) works from libnx with plain BSD sockets, and a homebrew downloader already does HTTPS this way with no portlibs. That keeps the TLS stack out of our own heap. Open: whether the built-in CA list contains Google's roots; if not, import just the Google roots through the service (a few KB).

**Measured (core only, counting allocator, real Stardew farm: 137 KB compressed on Switch, 3.28 MB plain on PC; includes the in-memory fake disk and cloud used by the test, so real numbers are somewhat lower)**
- Switch uploads its own save: peak about +1.1 MB. Nothing changed (full plan): +0.2 MB.
- Switch downloads a Mac-made save and converts it to the Switch format: peak about +7.6 MB (the plain 3.28 MB XML is held, inflated from the bundle and then compressed again).
- Mac side: about +11 to +14 MB, irrelevant on a Mac.
- Conclusion: uploading and checking already fit a small heap. Downloads that need conversion do not; they need a streaming path (inflate the bundle and deflate the farm in fixed chunks, hash while streaming, one file at a time), which brings the peak to about 2 files' working buffers plus the 137 KB output.

**Plan**
1. Core: a streaming path for bundle read, zlib transform and hashing with a fixed memory ceiling (target: a few hundred KB beyond the largest compressed file). Check against `core/tools/membudget.cpp` (`clang++ ... tools/membudget.cpp`, see its header) and add a ceiling check to the tests.
2. Switch HTTP adapter on the libnx `ssl` service.
3. Sysmodule shell (no screen) plus overlay (manual trigger, shows state), after the real save-data adapter has been proven on the console. Install is optional, off by default, with the kill switch and crash markers noted above.

### Streaming download built (2026-10-26)
- Bundled versions are now unpacked, verified, converted and written in fixed memory: `core/include/gss/stream.hpp`, `core/src/stream.cpp` (a bundle parser fed by a zlib inflate stream; each file is hashed against its manifest while it streams past, passed through the recipe's zlib steps as streams, and written to a temporary file; nothing replaces a real file until the whole version has verified and the local backup is made). New adapter hooks: `FileAccess::begin_write` (a piece-by-piece writer with commit/abort), `Codec::inflate_stream/deflate_stream`, an incremental `Sha256`. Implemented for the desktop and Switch file adapters and the zlib codec; a platform without them falls back to the old whole-buffer path.
- **Measured (real Stardew farm, Switch on a real disk): the Switch-side download of a Mac save with conversion went from about +7.6 MB peak to about +0.36 MB.** `make membudget` in `core/` prints the numbers and fails if the conversion download passes a 1.5 MB ceiling. Idle check: about +0.36 MB. Switch uploading its own save: about +1.1 MB (still whole-file reads; streaming the upload is the next saving).
- Behaviour change to note: a file that looks like zlib but cannot be unpacked is now an error that aborts the download with nothing changed (before: left as it is with a warning). 21 new checks (315 core checks pass); the new tests cover big files across piece boundaries, both conversion directions, excluded files, a damaged bundle leaving no partial files, and already-converted files.
- Next: stream the upload (read in pieces, deflate into the bundle), the `ssl`-service HTTP adapter, then the sysmodule.

### Streaming upload built (2026-10-26)
- Uploads now read each save file in pieces (`FileAccess::begin_read`), check it against its hash while it streams, and deflate it straight into the bundle (`pack_bundle` in `stream.cpp`; `layout::write_version_packed`). Snapshots hash files in pieces too (`hash_file`). Readers exist for the memory test disk, the desktop and the Switch adapters; platforms without them fall back to whole-file reads.
- `make membudget` (counts heap allocated by the core and shell code; zlib's own state, about 0.3 MB for deflate and 0.04 MB for inflate, is allocated by zlib and not counted here): Switch uploading its own save peaks at +0.43 MB (was +1.06 MB), a no-change check and a converting download show +0.00 MB beyond zlib's state. A Mac uploading a 3.3 MB plain save: +3.5 MB (was +14 MB). Together with the streaming download, the Switch side now needs well under 1 MB of heap beyond the network stack.
- 315 core checks and 28 UI checks pass; all shells rebuilt. Still not run on a Switch.

### Switch HTTPS on the console's own TLS service (built 2026-10-26, untested on hardware)
- `shells/switch-gui/source/sslhttp.cpp`: an `Http` adapter on libnx `ssl` plus BSD sockets, so no TLS library sits in our memory. It verifies certificates and host name (the console's built-in CA store has GTS Root R1 to R4 and the GlobalSign roots on firmware 11 and later, which covers Google), keeps one connection open per host (reuse and a retry on a stale connection), follows redirects, and reads fixed-length, chunked and close-delimited bodies. The response reader is a portable header (`shells/common/httpwire.hpp`) with 52 tests on a Mac (pieces of 1, 3, 7 and 4096 bytes; 204, 404; cut-off responses; retry only when nothing arrived).
- The app chooses at start: the TLS service, unless it cannot start or the file `sdmc:/config/GameSaveSync/use_curl` exists, in which case it uses libcurl with the bundled certificates as before. Unverified on hardware: the handshake, socket ownership (`DoNotCloseSocket` is set and this code closes the socket itself) and timeouts. First thing to try on the Switch: check the log for a "TLS handshake failed (0x...)" line and create `use_curl` if needed.
- Core: 367 checks pass.

## Learned from Rimsoo/SaveSync (2026-11-21)
Source studied: github.com/Rimsoo/SaveSync (GPLv3, C and libnx, Switch only, Steam Cloud). No code was copied; ideas only, because its licence would make our combined work GPLv3.

**Adopted now (built, tested off-device)**
- *Progress summaries.* Their conflict dialog warns when the destination looks further along (play hours for games they can parse, else 1.5 times the bytes). Ours: a recipe `summary` block names a plain file inside the save and the tags to read; Stardew reads `*/SaveGameInfo` (farm name, season, day, year, hours played; real tags checked on the user's save). The summary is stored in the manifest and `latest.json`, shown in the conflict screen with a "Looks further along" badge on the side with clearly more playtime (more than 5 percent and a minute), and appended to each game's status lines. `core/include/gss/summary.hpp`, `core/tests/test_summary.cpp`.
- *Preselected user first.* They use `accountGetPreselectedUser`, else the first user. Our save mount now tries the preselected user first, then the rest in order (a background job has no preselected user).
- *Clock check.* They warn when the year is outside 2025 to 2035 because a wrong date breaks TLS. The app now logs and puts a `warning` in `status.json` at start.
- Confirmed by them: `accountInitialize(AccountServiceType_System)` (what our job needed), `sslInitialize` plus `socketSslConnectionSetSocketDescriptor` plus verify options `PeerCa | HostName | DateCheck` from a homebrew app, and the exit order (account, ssl, curl, romfs, sockets last).

**Worth adopting next**
- *Remount and re-verify after commit* (they unmount, remount, re-read every file and compare hashes before reporting success). DONE 2026-11-21: `FileAccess::reopen(root)` is called before the post-download check; on the Switch it unmounts and mounts the save again, so the check reads what was really stored. Tested with a counter on the memory disk; real behaviour unproven on the console.
- *Add `DateCheck` to the TLS verify options.*
- *Slot units.* They sync "slot by slot" (a pattern with `#`). Our unit is the whole folder, so two devices playing different Stardew farms conflict. A per-farm unit (one unit per first path segment, declared in the recipe) would remove that.
- *Recipe status and test reports.* `verified`, `unverified`, `experimental` per entry and a "game test report" issue template (what was tested in each direction, versions, result). Maps to our "did the game load it?" evidence idea.
- *Catalog sources for later games:* the Ludusavi manifest (PC and Steam Cloud save paths), EdiZon configs (Switch save file names), titledb (title ids), ns-cross-save-games. Licences were not stated in their repo; check each before use.
- *Live logs without FTP:* they stream stdout over `nxlink`. We could too (and push builds with `nxlink` from the Mac), which would cut the FTP round trips. Their repo also has a sys-botbase remote driver for on-console automation.
- *Warnings:* do not start from the Album applet (memory limits), close the game before syncing, a save from another game version can freeze or be refused.

**What they do not do that we do:** automatic and background sync, Mac and handheld apps, our own storage, backups with retention, per-device versions, streaming in small memory, format conversion built into recipes. Their history log and backup layout (per-write backups on the SD card, no pruning) are simpler than ours.


## All-or-nothing downloads (2026-11-22)
Found by the multi-device random walk (`core/tests/test_fuzz.cpp`). A download wrote the new files one by one, so a crash or a failed write left a save made of two saves. Now `Sync::begin_apply` backs the local saves up and writes `pending/<game>.txt` (the backup's name) in the device's config folder before touching a save file; `end_apply` removes it after the result is verified. A failed download calls `rollback` straight away; an interrupted one (power cut) is undone by `recover`, which runs at the start of every `plan`. The random walk's rules: skip changes nothing; no half-written save after the next look; no failure without a fault; every save that reached the cloud (or lost a conflict) can be restored at the end; the devices converge.
