# GameSaveSync interface design (2026-10-25)

Goal: a graphical app on the Mac, the Switch and Linux handhelds (Knulli) that is clear, easy to use, has every feature the core has, and is plain on purpose. One interface, built once, so the three cannot drift apart.

## The idea: one interface, three thin shells

```
        core  (sync rules, recipes, Drive)           already built and tested
          |
        ui    (app screens, drawing, input, jobs)    written once, no platform code
          |
  +-------+-----------------+--------------------+
 Mac shell           Switch shell          Linux handheld shell
 (a window)          (the screen)          (the screen)
```

- **`ui` draws into a plain pixel buffer** (a software canvas, 32-bit colour). It has its own small widget set and an embedded font (Roboto, Apache-2.0, pre-rendered), so it needs no graphics library on any platform. A shell only has to do three things: show the buffer, turn its devices into the common input events, and give the app a place to keep its files.
- **The screens live in one `App` object**: `handle(input)`, `update()`, `draw(canvas)`. A screenshot test can run it on a desktop with no window, so every screen can be looked at and tested without hardware.
- **Mac:** a native window (Cocoa), mouse, keyboard and game controller. **Switch:** the console's framebuffer, controller and touch screen. **Linux handheld:** the framebuffer and the built-in buttons.
- Nothing here stops a fancier native Mac app later; it would sit on the same core.

## Input: the same ten things everywhere

Up, Down, Left, Right, **Accept** (A / Enter / click), **Back** (B / Esc / right-click), **Alt1** (X), **Alt2** (Y), **Menu** (+ / Start / Tab), **Page up / Page down** (L, R / Page keys). Plus *pointer* (mouse or touch: tap, drag to scroll) and *typed characters* where there is a keyboard.

Everything can be done with a controller alone. Pointer and keyboard are extras, never required. Typing a name uses an on-screen keyboard that a controller can drive.

## Screen layout

Every screen has the same three bands, so it is always clear where you are and what you can press:

```
+--------------------------------------------------------------------+
|  GameSaveSync                          [ Drive: signed in ]  Switch |  header: title, sign-in status, device
+--------------------------------------------------------------------+
|                                                                    |
|   (content: a list, a form, or a result)                           |  content
|                                                                    |
+--------------------------------------------------------------------+
|  A Select     B Back     X Sync all     Y Menu                     |  footer: what each button does here
+--------------------------------------------------------------------+
```

Dark background, large text, high contrast, one accent colour. Status uses colour and a word, never colour alone: **In sync**, **Ready to upload**, **Newer on Drive**, **Conflict**, **Not added**, **Needs sign-in**. Everything scales with the screen height (design size 720 high; a 480-high handheld screen is the same layout smaller).

## Screens

1. **Home.** The games on this device as rows: name, folder, last sync, status badge. Top right: Drive status and the device name. Actions: open a game, **Sync all** (X), **Add a game**, **Settings**. If not signed in, the first row is a clear "Sign in to Google Drive" call to action. Statuses are filled in by a **Check all** pass (it only reads, it changes nothing) and refreshed after any sync.
2. **Game.** One game: its folder, what the cloud has (version, device, time), what a sync would do in one plain sentence. Buttons: **Sync now**, **Check only**, **Versions**, **Change folder**, **Remove from this device**.
3. **Sync.** A short flow: *Checking...* then a **preview** (what will happen, how many files, "a backup is made first") then **Confirm**, then *Working...* with a progress line, then a **result** (what happened, where the backup is). Cancel is available until the work starts.
4. **Conflict.** When both sides changed: two cards side by side, "This device" and "Google Drive", each with files, changed time and where it came from. Three buttons: **Use this device's save**, **Use the Drive save**, **Decide later**. One line underneath: *The save you do not pick is kept on Drive and never deleted.*
5. **Versions.** Every version on Drive, newest first: time, device, files, badges **Active** and **Kept** (with the reason). Select one to **Restore** (with a confirm that says what will happen).
6. **Add a game.** Step 1: pick from the known games (recipes), or **Other game**. Step 2 (for a known game): this device's suggested folders, which exist or not, and **Choose another folder**. For a game that is already on Drive, the screen says so ("Drive already has Insaniquarium from Macbook, 12 files") and the choice is **Link to it** or, for a different game, **Start a new game** (name it with the on-screen keyboard). Step 3: the preview ("4 files, 3 KB") and **Add**.
7. **Folder picker.** A plain list of folders you can enter, a path bar, **Choose this folder**, and a sensible starting place per platform.
8. **Sign in.** The code, big, with the address to open on a phone, a countdown, and Cancel. Success returns to where you were.
9. **Settings.** Device name (on-screen keyboard), versions kept per device, Google client file status, sign out, **View log**, **About** (version, where files are kept, licenses).
10. **Log.** A scrolling list of what the app did, so a problem can be explained and copied off the device.

## Behaviour rules

- **Slow work never freezes the screen.** Network work runs on a worker; the screen keeps drawing, shows a spinner and the current step, and Back cancels where it can.
- **Nothing destructive without a confirm that says what will change.** Backups always happen first.
- **Errors say what happened and what to do next**, in plain words, and link to the log.
- **Remembers where you were:** the selected row and last folder survive a restart.
- **Syncing is automatic** (decided 2026-10-25): see DESIGN.md. The screens show live status, not buttons to press. Uploads and safe downloads happen by themselves; a conflict is the one thing that waits for the user. A "Sync now" button and a pause switch exist, but nobody needs them.

## Look and feel (v1)

Plain, not fancy. A dark theme with an accent colour; rows with clear focus (a bright outline plus a filled background); badges drawn as rounded pills; icons are simple shapes drawn in code (tick, warning, arrow, spinner, folder), so there is nothing to load. One embedded font (Roboto, Regular and Bold) in a few pixel sizes. Limited to the characters in that font, which covers English and most European names.

## Out of scope for the first interface

Animations beyond the spinner, themes, translation, voice or screen-reader support, a touch keyboard that pops up on its own, drag and drop, a background service when the app is closed, and the real Switch save-data adapter (a separate piece of work).

## Per-platform notes

- **Mac:** one resizable window (default 1100 x 700), mouse, keyboard, and a game controller if one is attached. Keeps its files in `~/.gss` (same as the command-line tool, so both can be used).
- **Switch:** 1280 x 720 docked or 720p handheld, A/B/X/Y and the touch screen; the sd card path starts at `sdmc:/switch`. Runs as a normal homebrew app.
- **Linux handheld (Knulli, RG34XXSP):** 720 x 480, the built-in buttons, drawn on the framebuffer. The device's real display and input setup has to be checked on the hardware first (a small probe script prints what it has), because Knulli varies by device.

## Build order

1. Font and canvas, widget helpers, theme. Screenshot test harness.
2. `App` with Home, Game, Sync, Conflict first (the daily path), checked by screenshots at both sizes.
3. The Mac window shell, so there is something real to click.
4. Versions, Add a game, Folder picker, Sign in, Settings, Log.
5. The Switch shell, then the Linux handheld shell (after the device probe).

## Open questions

- How the handheld's buttons map (RG34XXSP: D-pad, A B X Y, L1 R1, Start, Select) once seen on the device.
- Whether a Mac controller should be supported in the first build or after.


## Update 2026-10-25: automatic sync changes these screens

- **Home:** shows live status per game ("In sync", "Syncing...", "Needs you", "Waiting for the game to close") and a line "Syncing automatically. Last checked 14:02." The footer drops Sync all and Check all; it keeps Open, Sync now and Settings.
- **Game:** "Sync now" stays; "Check only" goes; when the status is a conflict the first button says "Resolve the conflict".
- **Settings:** Automatic sync (on or paused), "On battery" (less often, or pause), and on the Mac "Keep running in the menu bar".
- **Notifications:** the app queues messages ("Stardew Valley needs your decision") that a shell can show as system notifications and a dock or menu-bar badge.


## Build status 2026-10-25

Built and tested headless in `ui/` (C++17, no platform code):

- **Drawing:** software canvas, embedded Roboto (Regular and Bold, six sizes), rounded shapes, icons drawn in code, text wrapping and clipping. Checked by eye on screenshots at 1280 x 720 (Switch, Mac) and 720 x 480 (handheld).
- **Screens:** Home, Game, Sync (preview and conflict, used to resolve conflicts), Versions and restore, Add a game (known games, "Other game", and a "Drive already has this game" link check), Folder picker, Sign in, Settings (scrolls), Log, dialogs and an on-screen keyboard.
- **Automatic sync:** the scheduler is in the shared app (`ui/src/autosync.cpp`). 22 behaviour tests with simulated time cover: local saves going up by themselves, a newer save from another device arriving, a change uploaded only after the folder is quiet, a folder still being written left alone, a conflict never decided and the user told once, battery (checks less often, or pauses), Low Power Mode and sleep pausing it, a running game's saves left alone until it closes, the pause switch, being signed out, and quiet polling reading no save files.
- **Shells:** a shell supplies a `Platform` (files, clock, cloud, optional power, game-running and notification hooks) and calls `handle`, `update`, `draw`, `next_wake_seconds`. The Mac window, Switch and Linux handheld shells are the next piece; none exists yet.
