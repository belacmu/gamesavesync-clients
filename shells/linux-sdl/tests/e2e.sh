#!/bin/sh
# End-to-end test of the Linux handheld app on arm64, with no device: two handhelds sharing a folder "cloud", headless SDL.
# Usage: sh tests/e2e.sh   (after build-arm64.sh). Needs Docker. Prints PASS or FAIL lines and exits non-zero on failure.
#        LAYOUT=carryover sh tests/e2e.sh   the same run with both handhelds keeping their saves in Carryover's layout (shared library.json, games/<id>/).
set -e
LAYOUT="${LAYOUT:-own}"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="${WORK:-$(mktemp -d /tmp/gss-e2e.XXXXXX)}"
mkdir -p "$WORK"
docker build -q --platform linux/arm64 -t gss-handheld-test "$HERE/tests" >/dev/null

# one instance: name, then a command to run inside before the app starts
run_app() {  # $1 = name, $2 = seconds, $3 = optional script file inside /w
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$WORK":/w -v "$HERE/build-arm64":/app:ro -v "$ROOT/recipes/draft":/recipes:ro \
    -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_HOME=/w/$1/data -e GSS_CLOUD_FOLDER=/w/cloud -e GSS_PLATFORM=knulli \
    -e GSS_AUTOTEST=/w/$1/script.txt gss-handheld-test /app/gss-handheld
}
setup() {  # $1 = name
  mkdir -p "$WORK/$1/data/recipes" "$WORK/$1/saves" "$WORK/cloud"
  cp "$ROOT/recipes/draft/insaniquarium.v1.json" "$WORK/$1/data/recipes/insaniquarium.json"
  echo "{\"name\":\"Handheld $1\",\"width\":720,\"height\":480}" > "$WORK/$1/data/device.json"
  if [ "$LAYOUT" = carryover ]; then
    # this test platform is not a PC, so the game is put in the PC group outright (as the player would on its game screen)
    cat > "$WORK/$1/data/config.json" <<J
{"games":{"insaniquarium":{"location":"knulli-port","root":"/w/$1/saves"}},"device":"Handheld $1","carryover":true,"device_id":"device-$1"}
J
    echo '{"games":{"insaniquarium":{"choice":"pc"}}}' > "$WORK/$1/data/carryover.json"
  else
    cat > "$WORK/$1/data/config.json" <<J
{"games":{"insaniquarium":{"location":"knulli-port","root":"/w/$1/saves"}},"device":"Handheld $1"}
J
  fi
  printf 'idle 30\nshot /w/%s/home.bmp\nquit\n' "$1" > "$WORK/$1/script.txt"
}
fail=0
check() { if [ "$2" = "ok" ]; then echo "PASS  $1"; else echo "FAIL  $1"; fail=1; fi; }

setup a; setup b
head -c 700 /dev/urandom > "$WORK/a/saves/users.dat"; echo tank > "$WORK/a/saves/sim1.dat"; echo skip > "$WORK/a/saves/settings.txt"
run_app a 14 >/dev/null 2>"$WORK/a/err.txt" || true
if [ "$LAYOUT" = carryover ]; then
  [ -f "$WORK/cloud/library.json" ] && [ -n "$(ls "$WORK/cloud/games" 2>/dev/null)" ] && [ ! -e "$WORK/cloud/insaniquarium" ] && check "A uploaded in Carryover's layout (library.json, games/<id>/, no folder of our own)" ok || check "A uploaded in Carryover's layout (library.json, games/<id>/, no folder of our own)" no
else
  [ -n "$(ls "$WORK/cloud/insaniquarium" 2>/dev/null)" ] && check "A uploaded to the cloud folder" ok || check "A uploaded to the cloud folder" no
fi
run_app b 14 >/dev/null 2>"$WORK/b/err.txt" || true
cmp -s "$WORK/a/saves/users.dat" "$WORK/b/saves/users.dat" && check "B downloaded users.dat byte for byte" ok || check "B downloaded users.dat byte for byte" no
[ ! -e "$WORK/b/saves/settings.txt" ] && check "settings.txt was not synced" ok || check "settings.txt was not synced" no
echo "bigger tank" > "$WORK/b/saves/sim1.dat"
run_app b 14 >/dev/null 2>>"$WORK/b/err.txt" || true
run_app a 14 >/dev/null 2>>"$WORK/a/err.txt" || true
[ "$(cat "$WORK/a/saves/sim1.dat")" = "bigger tank" ] && check "A received B's change" ok || check "A received B's change" no
grep -q "Uploaded" "$WORK/a/data/log.txt" && check "A logged the upload" ok || check "A logged the upload" no
[ -s "$WORK/a/home.bmp" ] && check "A drew a screenshot headless" ok || check "A drew a screenshot headless" no
# ---- playing a game from the app: a third handheld whose recipe says how to start the game ----
# The "game" is a script that changes the save, prints where it ran, and exits. The app syncs first (C starts empty and downloads), takes the lock, hands the screen over
# (the window is closed and opened again), waits, uploads and releases. B then downloads what the game saved.
setup c
mkdir -p "$WORK/gamebin"
cat > "$WORK/gamebin/game.sh" <<'G'
#!/bin/sh
echo "ran in $(pwd) with $1 SDL=$GSS_PLAY_TEST" >> /w/c/game-ran.txt
echo "played with the app" > /w/c/saves/sim1.dat
sleep 2
exit 0
G
chmod +x "$WORK/gamebin/game.sh"
sed 's|"id": "knulli-port",|"id": "knulli-port", "launch": {"exe": "/w/gamebin/game.sh", "args": "--fullscreen", "env": {"GSS_PLAY_TEST": "on"}},|' "$ROOT/recipes/draft/insaniquarium.v1.json" > "$WORK/c/data/recipes/insaniquarium.json"
# the cursor starts on the first cover; Play is the button one press down
printf 'idle 20\nkey down\nkey accept\nidle 40\nshot /w/c/played.bmp\nquit\n' > "$WORK/c/script.txt"
run_app c 40 >/dev/null 2>"$WORK/c/err.txt" || true
grep -q "args\|ran in" "$WORK/c/game-ran.txt" 2>/dev/null && check "Play started the game from the app" ok || check "Play started the game from the app" no
grep -q -- "--fullscreen SDL=on" "$WORK/c/game-ran.txt" 2>/dev/null && check "the game got its arguments and environment" ok || check "the game got its arguments and environment" no
[ ! -e "$WORK/c/data/play-insaniquarium.json" ] && check "the play session ended cleanly (no marker left)" ok || check "the play session ended cleanly (no marker left)" no
[ -z "$(find "$WORK/cloud" -name lock.json 2>/dev/null)" ] && check "the cloud lock was released" ok || check "the cloud lock was released" no
grep -q "Playing: insaniquarium" "$WORK/c/data/log.txt" && grep -q "Game ended: insaniquarium" "$WORK/c/data/log.txt" && check "the app logged the session" ok || check "the app logged the session" no
[ -s "$WORK/c/played.bmp" ] && check "the screen came back after the game (a screenshot was drawn)" ok || check "the screen came back after the game (a screenshot was drawn)" no
if [ "$LAYOUT" = carryover ]; then
  grep -q "/w/gamebin/game.sh" "$WORK/cloud/library.json" && check "how to start the game was written into the shared library.json for this handheld" ok || check "how to start the game was written into the shared library.json for this handheld" no
fi
run_app b 14 >/dev/null 2>>"$WORK/b/err.txt" || true
[ "$(cat "$WORK/b/saves/sim1.dat")" = "played with the app" ] && check "what the game saved reached another handheld" ok || check "what the game saved reached another handheld" no
echo "work folder: $WORK"
exit $fail
