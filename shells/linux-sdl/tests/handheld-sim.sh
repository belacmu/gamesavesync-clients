#!/bin/sh
# The virtual handheld: the packaged app (dist/handheld) on a fake Knulli folder tree, in an arm64 container, driven like a person would.
#  1. The launcher script (GameSaveSync.sh) starts the app from the Ports folder and the app exits cleanly.
#  2. A virtual game controller presses real controller buttons: the A/B, d-pad and Start mapping works, screens open and close.
#  3. Adding a game with only the controller finds the Insaniquarium port's save folder by itself.
#  4. A real X11 window at the RG34XXSP size (720x480) opens, and the keyboard reaches the app through X11.
#  5. The probe script runs under busybox (what a minimal handheld has) and finds the saves.
# Usage: sh tests/handheld-sim.sh   (after build-arm64.sh and package.sh). Needs Docker.
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="${WORK:-$(mktemp -d /tmp/gss-hsim.XXXXXX)}"
fail=0
check() { if [ "$2" = "ok" ]; then echo "PASS  $1"; else echo "FAIL  $1"; fail=1; fi; }
docker build -q --platform linux/arm64 -t gss-handheld-test "$HERE/tests" >/dev/null

# ---- the fake Knulli folder tree ----
U="$WORK/userdata"
rm -rf "$U"; mkdir -p "$U/roms/ports" "$U/saves"
cp -R "$ROOT/dist/handheld/GameSaveSync" "$ROOT/dist/handheld/GameSaveSync.sh" "$U/roms/ports/"
mkdir -p "$U/roms/ports/insaniquarium/conf"
head -c 700 /dev/urandom > "$U/roms/ports/insaniquarium/conf/users.dat"
echo tank > "$U/roms/ports/insaniquarium/conf/sim1.dat"
mkdir -p "$WORK/cloud"
run() {  # $1 = extra docker args, then the shell command
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$U":/userdata -v "$WORK":/w -e GSS_CLOUD_FOLDER=/w/cloud -e SDL_AUDIODRIVER=dummy $1 gss-handheld-test sh -c "$2"
}
P=/userdata/roms/ports
mkdir -p "$U/roms/ports/GameSaveSync/data"
echo '{"name":"RG34XXSP","width":720,"height":480}' > "$U/roms/ports/GameSaveSync/data/device.json"

# Independent groups run side by side (each in its own copy of the folder tree and its own cloud folders), their output is printed in order:
#   G1 the launcher, the controller, adding a game, an X11 window, the probe   G2 self-update   G3 the background daemon and its switch   G4 the NextUI pak and the self-check
# (tools/dockrun.sh copies every mounted folder into the container and back out, so the groups must not share a work folder: each has its own, and its own copy of the tree.)
BASE="$WORK"
cp -R "$U" "$BASE/u1"; cp -R "$U" "$BASE/u2"; cp -R "$U" "$BASE/u3"
GROUPS_OUT="$BASE/groups"; mkdir -p "$GROUPS_OUT"

g1() {
  WORK="$BASE/g1"; mkdir -p "$WORK/cloud"; U="$BASE/u1"
# ---- 1. launcher + clean exit, with the game already added: it syncs the port's saves to the cloud ----
cat > "$U/roms/ports/GameSaveSync/data/config.json" <<J
{"games":{"insaniquarium":{"location":"knulli-port","root":"/userdata/roms/ports/insaniquarium/conf"}},"device":"RG34XXSP"}
J
printf 'wait 14\nshot /w/home.bmp\ndepth /w/depth-home\nquit\n' > "$WORK/script1.txt"
run "-e SDL_VIDEODRIVER=dummy -e GSS_AUTOTEST=/w/script1.txt" "cd $P && ./GameSaveSync.sh" >/dev/null 2>&1 || true
grep -q "exit code 0" "$U/roms/ports/GameSaveSync/data/launch.txt" && check "launcher started the app and it exited cleanly" ok || check "launcher started the app and it exited cleanly" no
[ -n "$(ls "$WORK/cloud/insaniquarium" 2>/dev/null)" ] && check "the port's saves reached the cloud" ok || check "the port's saves reached the cloud" no
[ -s "$WORK/home.bmp" ] && check "the home screen drew at 720x480" ok || check "the home screen drew at 720x480" no
[ "$(cat "$WORK/depth-home" 2>/dev/null)" = "1" ] && check "the app starts on the home screen" ok || check "the app starts on the home screen" no

# ---- 2. virtual controller: A on a cover opens the game page, B comes back, L switches to the Settings section where A opens a screen of its own, B closes it, and Start quits ----
printf 'wait 8\ndepth /w/p0\npad a\nwait 2\ndepth /w/p1\nshot /w/pad-game.bmp\npad b\nwait 1\ndepth /w/p2\npad lb\nwait 1\npad a\nwait 1\ndepth /w/p3\npad b\nwait 1\ndepth /w/p4\npad start\nwait 3\ndepth /w/p5\nquit\n' > "$WORK/script2.txt"
run "-e SDL_VIDEODRIVER=dummy -e GSS_VIRTUAL_PAD=1 -e GSS_AUTOTEST=/w/script2.txt" "cd $P && ./GameSaveSync.sh" >/dev/null 2>&1 || true
d() { cat "$WORK/$1" 2>/dev/null | tr -d '\n'; }
[ "$(d p0)" = "1" ] && [ "$(d p1)" = "2" ] && check "controller A opens the game screen" ok || check "controller A opens the game screen (depths: $(d p0) $(d p1))" no
[ "$(d p2)" = "1" ] && check "controller B goes back to home" ok || check "controller B goes back to home (depth $(d p2))" no
[ "$(d p3)" = "2" ] && [ "$(d p4)" = "1" ] && check "controller L reaches settings and B closes a screen there" ok || check "controller L reaches settings and B closes a screen there (depths: $(d p3) $(d p4))" no
[ "$(d p4)" = "1" ] && [ ! -e "$WORK/p5" ] && check "controller Start quits the app" ok || check "controller Start quits the app (the script ran on: $(d p5))" no

# ---- 3. add a game with the controller alone ----
rm -f "$U/roms/ports/GameSaveSync/data/config.json"; rm -rf "$WORK/cloud/"*
# the Add screen opens with three doors: the first is the frontend's ports (found by their launch scripts); the port is matched to the game of the same name, then its save folder is chosen
printf '#!/bin/sh\n' > "$U/roms/ports/Insaniquarium Deluxe.sh"
printf 'wait 8\npad a\nwait 2\ndepth /w/a1\npad a\nwait 3\ndepth /w/a1b\npad a\nwait 3\ndepth /w/a1c\npad a\nwait 5\ndepth /w/a2\nshot /w/add-place.bmp\npad a\nwait 3\ndepth /w/a3\npad a\nwait 5\ndepth /w/a4\nshot /w/add-after.bmp\nquit\n' > "$WORK/script3.txt"
run "-e SDL_VIDEODRIVER=dummy -e GSS_VIRTUAL_PAD=1 -e GSS_AUTOTEST=/w/script3.txt" "cd $P && ./GameSaveSync.sh" >/dev/null 2>&1 || true
if grep -q "insaniquarium/conf" "$U/roms/ports/GameSaveSync/data/config.json" 2>/dev/null; then check "adding Insaniquarium with the controller found the port's save folder" ok
else check "adding Insaniquarium with the controller found the port's save folder (depths $(d a1) $(d a2) $(d a3) $(d a4); config: $(cat "$U/roms/ports/GameSaveSync/data/config.json" 2>/dev/null))" no; fi

# ---- 4. a real X11 window at 720x480, keyboard through X11 ----
printf 'wait 7\ndepth /w/x0\nwait 8\ndepth /w/x1\nwait 2\nquit\n' > "$WORK/script4.txt"
run "-e SDL_VIDEODRIVER=x11 -e GSS_AUTOTEST=/w/script4.txt" "Xvfb :99 -screen 0 720x480x24 >/dev/null 2>&1 & sleep 2; export DISPLAY=:99; (sleep 6; xwininfo -root -tree | grep -i gamesavesync > /w/x11-tree.txt; sleep 4; xdotool search --name GameSaveSync windowfocus; sleep 1; xdotool key Down; sleep 1; xdotool key Return) & cd $P && ./GameSaveSync.sh" >/dev/null 2>&1 || true
grep -qi "720x480" "$WORK/x11-tree.txt" 2>/dev/null && check "the X11 window is 720x480" ok || check "the X11 window is 720x480 ($(head -c 150 "$WORK/x11-tree.txt" 2>/dev/null))" no
[ "$(d x0)" = "1" ] && [ "$(d x1)" = "2" ] && check "keyboard through X11 opens a game screen" ok || check "keyboard through X11 opens a game screen (depths $(d x0) $(d x1))" no

# ---- 5. the probe under busybox ----
cp "$ROOT/dist/knulli/probe.sh" "$U/roms/ports/probe.sh"
bash "$ROOT/tools/dockrun.sh" --rm -v "$U":/userdata -v "$WORK":/w alpine:3.20 sh -c "cd /userdata/roms/ports && sh ./probe.sh >/dev/null 2>&1; cp probe-result.txt /w/probe-result.txt" || true
grep -q "insaniquarium/conf/users.dat" "$WORK/probe-result.txt" 2>/dev/null && check "the probe (busybox) found the Insaniquarium save" ok || check "the probe (busybox) found the Insaniquarium save" no
}

g2() {
  WORK="$BASE/g2"; mkdir -p "$WORK/cloud"; U="$BASE/u2"
# ---- 5b. self-update: a release signed with the owner's key replaces the app and the new program runs; a forged one changes nothing ----
GSS="$ROOT/shells/desktop/build/gss"
if [ -x "$GSS" ] && [ -f "${GSS_UPDATE_KEY:-$HOME/.gss/update-key.hex}" ]; then
  APPDIR="$U/roms/ports/GameSaveSync"
  rm -rf "$WORK/cloud-up" "$WORK/upkg"; mkdir -p "$WORK/cloud-up" "$WORK/upkg"
  printf '#!/bin/sh\necho "UPDATED RUN" > "$GSS_HOME/updated.txt"\nexit 0\n' > "$WORK/upkg/gss-handheld"; chmod 755 "$WORK/upkg/gss-handheld"
  GSS_HOME="$WORK/gsshome" "$GSS" pack "$WORK/upkg" "$WORK/up.gsu" >/dev/null
  GSS_HOME="$WORK/gsshome" "$GSS" publish --version 9.0.0 --notes "test release" --folder "$WORK/cloud-up" --pkg handheld-arm64="$WORK/up.gsu" >/dev/null
  rm -f "$APPDIR/data/updated.txt"
  # Updates ask first on a handheld; this test is about the install itself (the signature check, the swap, the restart), so it says yes in advance.
  echo '{"auto_update":true}' > "$APPDIR/data/config.json"
  printf 'wait 16\nrestart\n' > "$WORK/script6.txt"
  run "-e SDL_VIDEODRIVER=dummy -e GSS_UPDATE_DELAY=2 -e GSS_CLOUD_FOLDER=/w/cloud-up -e GSS_AUTOTEST=/w/script6.txt" "cd $P && timeout 80 ./GameSaveSync.sh" >/dev/null 2>&1 || true
  grep -q "UPDATED RUN" "$APPDIR/data/updated.txt" 2>/dev/null && check "a signed update replaced the app, and the new program ran after the restart" ok || check "a signed update replaced the app, and the new program ran after the restart" no
  [ -f "$APPDIR/gss-handheld.prev" ] && head -c 4 "$APPDIR/gss-handheld.prev" | grep -q ELF && check "the old program was kept as gss-handheld.prev" ok || check "the old program was kept as gss-handheld.prev" no
  grep -q "Updated (handheld-arm64) to 9.0.0" "$APPDIR/data/log.txt" 2>/dev/null && check "the update was logged" ok || check "the update was logged" no
  # a forged release (version number raised after signing) must change nothing
  rm -f "$APPDIR/gss-handheld" "$APPDIR/gss-handheld.prev" "$APPDIR/data/updated.txt"; cp "$ROOT/dist/handheld/GameSaveSync/gss-handheld" "$APPDIR/gss-handheld"; sync; sleep 3
  sed -i.bak 's/9\.0\.0/9.9.9/' "$WORK/cloud-up/_updates/release.json" && rm -f "$WORK/cloud-up/_updates/release.json.bak"
  run "-e SDL_VIDEODRIVER=dummy -e GSS_UPDATE_DELAY=2 -e GSS_CLOUD_FOLDER=/w/cloud-up -e GSS_AUTOTEST=/w/script6.txt" "cd $P && timeout 40 ./GameSaveSync.sh" >/dev/null 2>&1 || true
  head -c 4 "$APPDIR/gss-handheld" | grep -q ELF && [ ! -f "$APPDIR/data/updated.txt" ] && grep -q "Update problem" "$APPDIR/data/log.txt" && check "a forged release changed nothing" ok || check "a forged release changed nothing (and the app ran and noticed)" no
  grep -q "not signed by the owner" "$APPDIR/data/log.txt" 2>/dev/null || grep -q "not signed" "$APPDIR/data/log.txt" 2>/dev/null && check "the forged release was reported" ok || check "the forged release was reported" no
  rm -f "$APPDIR/gss-handheld"; cp "$ROOT/dist/handheld/GameSaveSync/gss-handheld" "$APPDIR/gss-handheld"
else
  echo "SKIP  self-update test (needs shells/desktop/build/gss and the signing key)"
fi

}

g3() {
  WORK="$BASE/g3"; mkdir -p "$WORK/cloud"; U="$BASE/u3"
# ---- 5c. the background daemon: syncs with no window, notices a change while it runs, a second one syncs it down, only one runs at a time ----
{
  DA="$WORK/da"; DB="$WORK/db"; rm -rf "$DA" "$DB" "$WORK/cloud-d"; mkdir -p "$DA/data/recipes" "$DA/saves" "$DB/data/recipes" "$DB/saves" "$WORK/cloud-d"
  for X in "$DA" "$DB"; do cp "$ROOT/dist/handheld/GameSaveSync/recipes/insaniquarium.json" "$X/data/recipes/"; done
  echo '{"scan_seconds":3,"poll_seconds":5}' > "$DA/data/device.json"; cp "$DA/data/device.json" "$DB/data/device.json"
  printf '{"games":{"insaniquarium":{"location":"knulli-port","root":"/w/da/saves"}},"device":"Handheld A"}' > "$DA/data/config.json"
  printf '{"games":{"insaniquarium":{"location":"knulli-port","root":"/w/db/saves"}},"device":"Handheld B"}' > "$DB/data/config.json"
  head -c 600 /dev/urandom > "$DA/saves/users.dat"; echo "tank one" > "$DA/saves/sim1.dat"
  APP=/userdata/roms/ports/GameSaveSync
  daemon_run() {  # $1 = A or B (dir), $2 = shell snippet to run while it runs
    bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$U":/userdata -v "$WORK":/w -e GSS_CLOUD_FOLDER=/w/cloud-d -e GSS_HOME=/w/$1/data -e GSS_PLATFORM=knulli gss-handheld-test \
      sh -c "cd $APP && (./gss-handheld --daemon >/w/$1/daemon.out 2>&1 &) ; sleep 2; $2; sleep 1" >/dev/null 2>&1 || true
  }
  daemon_run da "sleep 16; echo 'tank two, bigger' > /w/da/saves/sim1.dat; ./gss-handheld --daemon > /w/da/second.out 2>&1; sleep 22; kill \$(cat /w/da/data/daemon.pid)"
  [ -s "$WORK/da/data/alive.txt" ] && [ -s "$WORK/da/data/status.json" ] && check "the daemon runs with no window and reports it is alive" ok || check "the daemon runs with no window and reports it is alive" no
  grep -q "already running" "$WORK/da/second.out" 2>/dev/null && check "a second daemon does not start" ok || check "a second daemon does not start" no
  N=$(ls "$WORK/cloud-d/insaniquarium/versions" 2>/dev/null | wc -l | tr -d ' ')
  [ "${N:-0}" -ge 2 ] && check "it uploaded the first save and then the change made while it was running ($N versions)" ok || check "it uploaded the first save and then the change made while it was running (${N:-0} versions)" no
  daemon_run db "sleep 22; kill \$(cat /w/db/data/daemon.pid)"
  [ "$(cat "$WORK/db/saves/sim1.dat" 2>/dev/null)" = "tank two, bigger" ] && cmp -s "$WORK/da/saves/users.dat" "$WORK/db/saves/users.dat" && check "a second handheld's daemon brought the newest save down" ok || check "a second handheld's daemon brought the newest save down" no
  ! grep -q "fatal\|Segmentation\|terminate" "$WORK/da/daemon.out" "$WORK/db/daemon.out" 2>/dev/null && check "the daemons ended cleanly" ok || check "the daemons ended cleanly" no
}

# ---- 5d. Settings > Sync in the background installs the boot service, starts the daemon, and turns it off again ----
{
  DC="$WORK/dc"; rm -rf "$DC"; mkdir -p "$DC/data" "$DC/saves" "$U/system"
  printf 'wait 3\nbg on\nwait 6\nbg off\nwait 2\nquit\n' > "$WORK/script7.txt"
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$U":/userdata -v "$WORK":/w -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_CLOUD_FOLDER=/w/cloud-dd -e GSS_HOME=/w/dc/data -e GSS_PLATFORM=knulli -e GSS_AUTOTEST=/w/script7.txt gss-handheld-test \
    sh -c "cd /userdata/roms/ports/GameSaveSync && ./gss-handheld; ls -l /userdata/system/services/ > /w/dc/after-off.txt 2>&1; cat /w/dc/data/bg-result.txt > /w/dc/result-last.txt" >/dev/null 2>&1 || true
  grep -q "^0 \|^1 " "$DC/data/bg-result.txt" 2>/dev/null && check "the app ran the background switch" ok || check "the app ran the background switch" no
  # the service file existed while it was on: check by running 'on' alone and keeping the container
  printf 'wait 3\nbg on\nwait 5\nquit\n' > "$WORK/script8.txt"
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$U":/userdata -v "$WORK":/w -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_CLOUD_FOLDER=/w/cloud-dd -e GSS_HOME=/w/dc/data -e GSS_PLATFORM=knulli -e GSS_AUTOTEST=/w/script8.txt gss-handheld-test \
    sh -c "cd /userdata/roms/ports/GameSaveSync && ./gss-handheld; cp /userdata/system/services/gamesavesync /w/dc/service.txt; ls -l /userdata/system/services/gamesavesync > /w/dc/service-ls.txt; sleep 2; [ -s /w/dc/data/alive.txt ] && echo alive > /w/dc/alive-seen.txt" >/dev/null 2>&1 || true
  grep -q -- "--daemon" "$DC/service.txt" 2>/dev/null && grep -q "^-rwx" "$DC/service-ls.txt" 2>/dev/null && check "turning it on writes an executable boot service that starts the daemon" ok || check "turning it on writes an executable boot service that starts the daemon" no
  [ ! -e "$U/system/services/gamesavesync" ] || rm -f "$U/system/services/gamesavesync"
  [ -f "$DC/after-off.txt" ] && { [ ! -s "$DC/after-off.txt" ] || ! grep -q gamesavesync "$DC/after-off.txt"; } && check "turning it off removes the service" ok || check "turning it off removes the service" no
}

}

g4() {
  WORK="$BASE/g4"; mkdir -p "$WORK"
# ---- 5e. BaseOS + NextUI: the real Tools pak launcher, and the boot hook (.userdata/h700/.hooks/boot.d) ----
{
  NU="$WORK/nui"; rm -rf "$NU"; PAK="$NU/Tools/h700/GameSaveSync.pak"
  mkdir -p "$PAK" "$NU/.userdata/h700" "$NU/.system/h700/lib" "$NU/saves-nu"
  cp -R "$ROOT/dist/nextui/GameSaveSync.pak/." "$PAK/"; rm -rf "$PAK/app/data"
  printf 'wait 3\nbg on\nwait 4\nquit\n' > "$WORK/script9.txt"
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$NU":/mnt/SDCARD -v "$WORK":/w -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_CLOUD_FOLDER=/w/cloud-n -e GSS_AUTOTEST=/w/script9.txt gss-handheld-test \
    sh -c "sh /mnt/SDCARD/Tools/h700/GameSaveSync.pak/launch.sh; ls -l /mnt/SDCARD/.userdata/h700/.hooks/boot.d/ > /w/nui-hook-ls.txt 2>&1; cp /mnt/SDCARD/.userdata/h700/.hooks/boot.d/gamesavesync.sh /w/nui-hook.txt; sleep 2; ls /mnt/SDCARD/.userdata/shared/GameSaveSync > /w/nui-home.txt 2>&1" >/dev/null 2>&1 || true
  grep -q "exit code 0" "$NU/.userdata/shared/GameSaveSync/launch.txt" 2>/dev/null && check "the NextUI pak launcher starts the app (home on the SD card, platform baseos)" ok || check "the NextUI pak launcher starts the app (home on the SD card, platform baseos)" no
  grep -q "^-rwx" "$WORK/nui-hook-ls.txt" 2>/dev/null && grep -q -- "--daemon" "$WORK/nui-hook.txt" 2>/dev/null && grep -q "GSS_PLATFORM=baseos" "$WORK/nui-hook.txt" 2>/dev/null && check "turning background sync on writes an executable NextUI boot hook" ok || check "turning background sync on writes an executable NextUI boot hook" no
  grep -q "alive.txt" "$WORK/nui-home.txt" 2>/dev/null && check "the boot hook starts the daemon (alive file appears)" ok || check "the boot hook starts the daemon (alive file appears)" no
  printf 'wait 3\nbg on\nwait 3\nbg off\nwait 2\nquit\n' > "$WORK/script10.txt"
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$NU":/mnt/SDCARD -v "$WORK":/w -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_CLOUD_FOLDER=/w/cloud-n -e GSS_AUTOTEST=/w/script10.txt gss-handheld-test \
    sh -c "sh /mnt/SDCARD/Tools/h700/GameSaveSync.pak/launch.sh; ls /mnt/SDCARD/.userdata/h700/.hooks/boot.d/ > /w/nui-hook-after-off.txt 2>&1; sleep 2; [ -e /mnt/SDCARD/.userdata/shared/GameSaveSync/daemon.pid ] && echo running > /w/nui-pids.txt; echo ran > /w/nui-off-ran.txt" >/dev/null 2>&1 || true
  [ -f "$WORK/nui-hook-after-off.txt" ] && [ -f "$WORK/nui-off-ran.txt" ] && ! grep -q gamesavesync "$WORK/nui-hook-after-off.txt" 2>/dev/null && [ ! -s "$WORK/nui-pids.txt" ] && check "turning it off removes the hook and stops the daemon" ok || check "turning it off removes the hook and stops the daemon" no
}

# ---- 5f. the self-check runs headless and reports ----
{
  sh -c "true"
  bash "$ROOT/tools/dockrun.sh" --rm --platform linux/arm64 -v "$NU":/mnt/SDCARD -v "$WORK":/w -e SDL_VIDEODRIVER=dummy -e SDL_AUDIODRIVER=dummy -e GSS_CLOUD_FOLDER=/w/cloud-n -e GSS_HOME=/mnt/SDCARD/.userdata/shared/GameSaveSync -e GSS_PLATFORM=baseos gss-handheld-test \
    sh -c "cd /mnt/SDCARD/Tools/h700/GameSaveSync.pak/app && ./gss-handheld --selftest > /w/selftest.out 2>&1; echo \$? > /w/selftest.rc" >/dev/null 2>&1 || true
  [ "$(cat "$WORK/selftest.rc" 2>/dev/null)" = "0" ] && grep -q "PASS  Data folder can be written and read" "$WORK/selftest.out" 2>/dev/null && grep -q "SD card takes a 64 KiB write quickly" "$WORK/selftest.out" 2>/dev/null && check "the headless self-check runs and reports the handheld's own checks" ok || check "the headless self-check runs and reports the handheld's own checks" no
}

}

( g1 ) > "$GROUPS_OUT/g1.txt" 2>&1 &
( g2 ) > "$GROUPS_OUT/g2.txt" 2>&1 &
( g3 ) > "$GROUPS_OUT/g3.txt" 2>&1 &
( g4 ) > "$GROUPS_OUT/g4.txt" 2>&1 &
wait
cat "$GROUPS_OUT/g1.txt" "$GROUPS_OUT/g2.txt" "$GROUPS_OUT/g3.txt" "$GROUPS_OUT/g4.txt"
grep -q '^FAIL' "$GROUPS_OUT"/g?.txt && fail=1
echo "work folder: $WORK"
exit $fail
