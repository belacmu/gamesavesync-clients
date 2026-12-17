#!/bin/sh
# Builds, packs, signs and publishes a release to your Drive (or a plain folder for testing).
#   sh tools/publish-update.sh 0.3.0 "What changed, in plain words" [--min-version 0.2.0] [--folder DIR] [--skip-build]
# Needs: the signing key (gss update-keygen, once), and for Drive: gss login (once). Switch packages need DEVKITPRO and are skipped without it.
# --min-version says the oldest version that may keep syncing; older ones wait until they are updated (use it when the save format changes).
set -e
cd "$(dirname "$0")/.."
VERSION="$1"; NOTES="$2"; shift 2 || { echo "usage: sh tools/publish-update.sh VERSION \"notes\" [--min-version V] [--folder DIR] [--skip-build]"; exit 2; }
MIN=""; FOLDER=""; BUILD=1
while [ $# -gt 0 ]; do
  case "$1" in
    --min-version) MIN="$2"; shift 2;;
    --folder) FOLDER="$2"; shift 2;;
    --skip-build) BUILD=0; shift;;
    *) echo "unknown option $1"; exit 2;;
  esac
done
OUT="${OUT:-/tmp/gss-release-$VERSION}"; rm -rf "$OUT"; mkdir -p "$OUT/recipes" "$OUT/app" "$OUT/job"
if [ "$BUILD" = 1 ]; then
  # every app reports the version it was built as
  sed -i.bak "s/#define GSS_VERSION \".*\"/#define GSS_VERSION \"$VERSION\"/" core/include/gss/version.hpp && rm -f core/include/gss/version.hpp.bak
  echo "== building"
  (cd shells/desktop && make >/dev/null)
  (cd shells/mac-app && rm -rf build && make >/dev/null)
  if command -v docker >/dev/null 2>&1; then (cd shells/linux-sdl && sh build-arm64.sh >/dev/null && sh package.sh >/dev/null); fi
  if [ -n "$DEVKITPRO" ]; then
    (cd shells/switch-gui && make clean >/dev/null && make >/dev/null)
    (cd shells/switch-sysmodule && make clean >/dev/null && make >/dev/null)
    (cd shells/switch-overlay && make clean >/dev/null && make >/dev/null)
    sh tools/package-switch.sh >/dev/null
  fi
fi
GSS=shells/desktop/build/gss
PKG=""
add() { PKG="$PKG --pkg $1=$2"; }
echo "== packing"
$GSS pack shells/mac-app/build/GameSaveSync.app "$OUT/mac.gsu" && add mac "$OUT/mac.gsu"
if [ -x dist/handheld/GameSaveSync/gss-handheld ]; then $GSS pack dist/handheld/GameSaveSync "$OUT/handheld-arm64.gsu" && add handheld-arm64 "$OUT/handheld-arm64.gsu"; fi
cp shells/switch-gui/romfs/recipes/*.json "$OUT/recipes/"; $GSS pack "$OUT/recipes" "$OUT/recipes.gsu" && add recipes "$OUT/recipes.gsu"
if [ -f dist/switch/GameSaveSync.nro ]; then
  cp dist/switch/GameSaveSync.nro "$OUT/app/"; [ -f dist/switch/overlay/switch/.overlays/GameSaveSync.ovl ] && cp dist/switch/overlay/switch/.overlays/GameSaveSync.ovl "$OUT/app/"
  $GSS pack "$OUT/app" "$OUT/switch-app.gsu" && add switch-app "$OUT/switch-app.gsu"
  cp dist/switch/sysmodule/atmosphere/contents/4200000000475353/exefs.nsp "$OUT/job/"
  $GSS pack "$OUT/job" "$OUT/switch-job.gsu" && add switch-job "$OUT/switch-job.gsu"
fi
echo "== publishing $VERSION"
ARGS="--version $VERSION --notes"
[ -n "$MIN" ] && MINARG="--min-version $MIN" || MINARG=""
[ -n "$FOLDER" ] && FOLDERARG="--folder $FOLDER" || FOLDERARG=""
# shellcheck disable=SC2086
$GSS publish --version "$VERSION" --notes "$NOTES" $MINARG $FOLDERARG $PKG
echo "Done. Devices pick it up within a few hours, or at once with Settings > Updates > Check again."
