# Updating the apps by themselves

Updates travel through your own Google Drive (a folder named `_updates` next to the game folders), signed with a key only you hold.
Nothing is hosted anywhere else.

## How it works
- **You publish** from this Mac: `sh tools/publish-update.sh 0.3.0 "what changed, in plain words"`. It builds everything, packs one file per kind of
  device, signs the release description and uploads packages first, signature last.
- **Every device checks** about 2 seconds after it starts and every 6 hours (Settings > Updates > Check again does it at once). It reads
  `release.json` and `release.sig`, checks the signature against the public key built into the app (`core/include/gss/update_key.hpp`), and only
  then looks at anything else. A release signed by someone else, or edited after signing, is ignored and logged ("Update problem").
- **Packages** are checked against the signed size and SHA-256 before anything is written. Files are written next to their targets first and
  swapped in last; the old program is kept (`gss-handheld.prev`, `GameSaveSync.nro.old`, `exefs.nsp.old`).
- **Game recipes** (paths, tested/guess labels) are data: they update by themselves on every device, silently, whenever a release has them.
  A recipe with a higher `revision` beats the copy built into the app.
- **Required updates:** `--min-version 0.3.0` on publish says older versions must not sync any more (use it when the save format changes). They show
  "Update needed before syncing" and wait. Without `--min-version` nothing is forced.

## Who installs what, and when
| Device | Installs | Behaviour |
|---|---|---|
| Mac | `mac` (the whole .app) | by itself; then "Restart now" in Settings > Updates (or the home screen line) |
| Linux handheld | `handheld-arm64` (program, libraries, recipes) | asks first (Settings > Updates > Install); restart from there, or just start it again |
| Switch app + overlay | `switch-app` (.nro and .ovl) | asks first (Settings > Updates > Install); then "Restart now" returns to the new program |
| Switch background job | `switch-job` (exefs.nsp) | only when you choose "Install + background job"; runs after the next console restart; old file kept as `exefs.nsp.old` |

Setting `"auto_update": true` (or false) in `config.json` overrides the defaults above.

## One-time setup (done once on this Mac)
1. `shells/desktop/build/gss update-keygen --header core/include/gss/update_key.hpp` made the key. The private half is `~/.gss/update-key.hex`.
   **Back it up** (a password manager is fine). If it is lost, installed apps can never be updated again by themselves and must be replaced by hand.
2. `shells/desktop/build/gss login --client PATH/google_client.json` once, so publishing can write to your Drive.
3. Devices built before this feature (including everything already on your Switch and Mac) need one manual install of a build that contains it.

## Testing without Drive
`sh tools/publish-update.sh 0.3.0 "test" --folder /tmp/channel` writes the same files to a plain folder; point an app at it with
`GSS_CLOUD_FOLDER=/tmp/channel`. `shells/linux-sdl/tests/handheld-sim.sh` does exactly this in a container: a signed release replaces the app and
the new program runs after the restart; a release whose version was raised after signing changes nothing.

## If something goes wrong
- A device that cannot reach the channel just carries on with what it has.
- Mac or handheld: put `gss-handheld.prev` (or the old app) back.
- Switch app: delete `GameSaveSync.nro` and rename `GameSaveSync.nro.old` to `GameSaveSync.nro`.
- Switch job that stops the console starting: take the SD card out and rename `exefs.nsp.old` over `exefs.nsp` (or delete `boot2.flag`).
