# GameSaveSync: a Carryover client (read this before changing anything)

These apps (Switch, Linux handheld) are **clients of Carryover** (github.com/akfaiz/carryover), not their own product. The owner's rule, said more than once: "we don't want to stray too far from Carryover"; "we are making carryover versions for switch and handheld". A feature that works but is not how Carryover does it is a defect, not a finished feature.

## Before you design or build any screen, setting, flow or stored value
1. **Look up how Carryover does it, first, and say what you found** (in your reply and in the code comment): `sh tools/upstream-lookup.sh <word>` (their pages, services, docs, changelog; `-f` prints the matching files). The checkout is `~/.cache/carryover-upstream`; `sh tools/upstream-check.sh` updates it and shows what changed since our pin.
2. **Follow it**: same words, same place in the UI, same stored fields in the shared library (`library.json`, devices, launch, slots), same behaviour. Reuse their model; our screens are a small version of their desktop UI (D-pad and 480x320 friendly), not a new design.
3. **If it cannot be the same** (no mouse, a console's rules, memory limits of the Switch job), differ as little as possible and write the difference in `PARITY.md` > "Where we differ from Carryover, and why" **in the same change**.
3b. When you add something the parity list marks missing, change its mark in `parity/carryover.tsv` in the same change.
4. If Carryover has no such thing, ask the owner before inventing it. Never invent cloud-format features Carryover lacks.
5. Anything we store for a game that Carryover also stores (launch, paths, slots, devices) goes **into the shared library too**, so every device and Carryover's own apps see it.

## Mistakes already made (do not repeat)
- 2026-12-17: added "How it starts" as a More-menu item with a device-only setting, from the owner's one-line request, without reading Carryover. Carryover keeps launch in the game's **Edit** page ("Launch on this device": Executable, Arguments, Advanced: working directory, wait for process, environment) and in the shared library. Redone to match.

## Working here
- Checks: `DEVKITPRO=/opt/devkitpro sh tools/check-all.sh` (about 5 minutes; `quick` about 100 s). Package: `sh tools/package-switch.sh`.
- Devices: Switch over `sh tools/console-session.sh push` (app closed on the console; login in `private/switch-ftp.conf`, never print it). Handheld: USB only for big files (adb, or USB storage mode); log changes in `~/Downloads/BaseOS-NextUI/DEVICE_CHANGES.md`.
- Never upload the repack GTA Vice City game data to any device. Builds bundle Carryover's Google login: remove it before anything goes public.
- The owner talks to Carryover's developer. Never write to him, or post an issue, without the owner's go-ahead and approval of the exact text.
