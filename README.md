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
| `SWITCH_STATUS.md` | Current state of the Switch client: what works on a console, what is untried, known problems |

## Building and checking
- **Core tests** (the part Carryover's layout is checked against; needs only `clang++`, `make` and zlib): `cd core && make test`. On Linux add `ASAN_OPTIONS=detect_leaks=0`.
- **Everything that needs no device**: `sh tools/check-all.sh quick` on a Mac (about 90 s), or `DEVKITPRO=/opt/devkitpro sh tools/check-all.sh` for the full run with the Switch cross-compile and the handheld containers (needs [devkitPro](https://devkitpro.org) and Docker; about 5 minutes).
- **Shared fixtures**: `fixtures/` holds cloud folders written by Carryover's own engine, with what a client must read in each (see `fixtures/README.md`); `core/tests/test_fixtures.cpp` checks ours against them.
- **Carryover's engine as referee**: `RUN=1 sh tools/upstream-check.sh` copies the Go tests in `core/tools/carryover/` into a checkout of Carryover and runs them (needs Go).
- **Switch**: `cd shells/switch-gui && make`, `cd ../switch-sysmodule && make`, `cd ../switch-overlay && make` (devkitPro; the overlay also needs [libtesla](https://github.com/WerWolv/libtesla) cloned into `shells/switch-overlay/libtesla`). `sh tools/package-switch.sh` puts them in `dist/switch`.
- **Handheld**: `sh shells/linux-sdl/build-arm64.sh` (Docker; builds for 64-bit ARM Linux with the same libc as BaseOS), then `sh shells/linux-sdl/package.sh`.
- **Google sign-in**: the apps need a Google OAuth client of your own ("TVs and Limited Input devices"). Put its JSON in `private/google_client.json` before packaging; it is not part of this repository. Or copy Carryover's own `rclone.conf` (and `settings.json`) to the device and the app uses Carryover's login and folder.

## Secrets
Nothing in the source holds a login. The packaging scripts copy `private/google_client.json` and (optionally) a Carryover `rclone.conf` into the packages, so keep `private/` and `dist/` out of git and never share a package built with them.

## License
GPL-3.0, the same as Carryover (`LICENSE`). Third-party pieces keep their own licences: Roboto (Apache 2.0, `ui/src/fontdata.cpp`), the Ludusavi game manifest (MIT), stb_image, and the CA bundle.

## Status
Work in progress, unofficial and experimental. What has been seen working on a Switch, and what has not, is in `SWITCH_STATUS.md`; where we differ from Carryover is in `PARITY.md`.
