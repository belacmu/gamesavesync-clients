# GameSaveSync

Two clients for [Carryover](https://github.com/akfaiz/carryover): one for the Nintendo Switch and one for Linux handhelds (BaseOS + NextUI, tested on an Anbernic RG34XX SP). They read and write Carryover's Google Drive layout (library.json, manifests, locks, backups) so a save started on a PC can continue on a console.

Written in C++ from Carryover's documented cloud layout. No Carryover source is copied. Carryover's real Go engine is used as the referee: see `UPSTREAM.md` and `core/tools/carryover/`.

| Folder | What |
|---|---|
| `core/` | Cloud layout, sync decisions, locks, backups, zstd reader, library.json |
| `ui/` | Controller-driven screens shared by both clients, with UI tests |
| `shells/switch-gui`, `switch-sysmodule`, `switch-overlay` | Switch app, background job, overlay |
| `shells/linux-sdl` | Handheld app and daemon |
| `shells/switch-sim`, `shells/desktop` | Virtual Switch and desktop shell used by the tests |
| `recipes/` | Game database and save conversion recipes |
| `PARITY.md`, `UPSTREAM.md` | Where we follow or differ from Carryover, and how we keep up with its releases |

Checks: `DEVKITPRO=/opt/devkitpro sh tools/check-all.sh` (needs Docker and devkitPro).

## Secrets
Nothing in the source holds a login. The packaging scripts copy `private/google_client.json` and (optionally) a Carryover `rclone.conf` into the packages, so keep `private/` and `dist/` out of git and never share a package built with them.

## License
GPL-3.0, the same as Carryover (`LICENSE`). Third-party pieces keep their own licences: Roboto (Apache 2.0, `ui/src/fontdata.cpp`), the Ludusavi game manifest (MIT), stb_image, and the CA bundle.

## Status
Work in progress. Not yet tried on every device; see `PARITY.md`.
