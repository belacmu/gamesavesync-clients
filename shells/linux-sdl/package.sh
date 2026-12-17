#!/bin/sh
# Refreshes dist/handheld from the newest arm64 build and the draft recipes. Run after build-arm64.sh.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
DEST="$ROOT/dist/handheld/GameSaveSync"
[ -x "$HERE/build-arm64/gss-handheld" ] || { echo "run build-arm64.sh first"; exit 1; }
mkdir -p "$DEST/recipes"
cp "$HERE/build-arm64/gss-handheld" "$DEST/gss-handheld"
rm -rf "$DEST/lib"; cp -R "$HERE/build-arm64/lib" "$DEST/lib"
# every recipe, not a list of names: a new one was left out of the package that way
for draft in "$ROOT"/recipes/draft/*.v1.json; do cp "$draft" "$DEST/recipes/$(basename "$draft" .v1.json).json"; done
cp "$ROOT/recipes/gamedb/games.tsv" "$DEST/recipes/games.tsv"
echo "dist/handheld refreshed"
# The BaseOS + NextUI Tools pak: the same app inside GameSaveSync.pak/app, plus the launcher. The Google client file (private/, yours only)
# is put inside when present, so the pak arrives already set up for sign-in.
PAK="$ROOT/dist/nextui/GameSaveSync.pak"
mkdir -p "$PAK"; rm -rf "$PAK/app"; cp -R "$DEST" "$PAK/app"; rm -rf "$PAK/app/data"
[ -f "$ROOT/private/google_client.json" ] && cp "$ROOT/private/google_client.json" "$PAK/app/google_client.json" && echo "client file bundled in the pak"
# Carryover's Google login, if you put its two files in private/ (rclone.conf, and settings.json named carryover_settings.json there): with them the pak shares Carryover's
# own Drive folder and needs no sign-in on the device.
[ -f "$ROOT/private/rclone.conf" ] && cp "$ROOT/private/rclone.conf" "$PAK/app/rclone.conf" && echo "Carryover's login bundled in the pak"
[ -f "$ROOT/private/carryover_settings.json" ] && cp "$ROOT/private/carryover_settings.json" "$PAK/app/settings.json"
echo "dist/nextui/GameSaveSync.pak refreshed"
