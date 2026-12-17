GameSaveSync Tesla overlay (prototype, compiles, NOT tested on a console)

What it shows: whether the background job is running (a heartbeat file), its mode, a banner when something needs you,
one row per game with a plain-words state, and two actions: Sync now, and Pause or Resume. It reads
sdmc:/config/GameSaveSync/status.json and alive.txt and writes request.json (the job reads and deletes it within a few seconds).

All wording and decisions are in shells/common/overlay_model.hpp, which has tests (core: make test, "overlay model").
source/main.cpp is only the libtesla drawing glue.

To build: libtesla (https://github.com/WerWolv/libtesla, GPLv2, header only) must be in shells/switch-overlay/libtesla
(git clone it there), then run `make` in this folder.
Install: copy GameSaveSync.ovl to sdmc:/switch/.overlays/ . Open it with the Tesla combo (default: L + D-pad down + right stick click).
Requires Tesla (nx-ovlloader and Tesla-Menu) on the console.
