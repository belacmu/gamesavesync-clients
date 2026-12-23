#!/bin/sh
# Everything that can be checked without a device. Run from the SaveSync folder:
#   sh tools/check-all.sh          everything (the Switch cross-compile when DEVKITPRO is set, and the container steps when Docker is there)
#   sh tools/check-all.sh quick    the Mac-side checks only: no Switch cross-compile, no containers (about a minute and a half)
# Independent steps run at the same time; the virtual Switch (timing based) runs alone, and so do the container steps. A step that fails fails the run
# (its last lines are shown). Each step's time is printed, so slow ones show.
# Needs: clang++, make, and for the container steps Docker. Switch targets also need devkitPro (DEVKITPRO=/opt/devkitpro).
cd "$(dirname "$0")/.." || exit 1
MODE="${1:-full}"
OUT="$(mktemp -d /tmp/gss-check.XXXXXX)"
BEGIN=$(date +%s)
FAILED=0
LASTPID=""

# start NAME "description" DIR command...   runs in the background; its output, exit code and time are kept for report
start()
{
  name="$1"; desc="$2"; dir="$3"; shift 3
  echo "$desc" > "$OUT/$name.desc"
  ( cd "$dir" || exit 1; s=$(date +%s); "$@" > "$OUT/$name.log" 2>&1; rc=$?; echo $(( $(date +%s) - s )) > "$OUT/$name.sec"; echo "$rc" > "$OUT/$name.rc" ) &
  LASTPID=$!
}

# report NAME...   prints each finished step in the order given
report()
{
  for name in "$@"; do
    rc=$(cat "$OUT/$name.rc" 2>/dev/null || echo 1)
    sec=$(cat "$OUT/$name.sec" 2>/dev/null || echo 0)
    desc=$(cat "$OUT/$name.desc")
    last=$(grep -v '^[[:space:]]*$' "$OUT/$name.log" | tail -1 | cut -c1-90)
    if [ "$rc" = "0" ]; then
      printf '   ok     %-62s %4ss  %s\n' "$desc" "$sec" "$last"
    else
      FAILED=1
      printf '   FAILED %-62s %4ss  (exit %s)\n' "$desc" "$sec" "$rc"
      tail -40 "$OUT/$name.log" | sed 's/^/        | /'
    fi
  done
}

# The Switch app embeds the shipped recipes at build time, so they are refreshed first.
echo "== recipes"
sh tools/sync-recipes.sh || exit 1

# ---- phase 1: builds and the independent checks, all at once ----
echo "== building and checking (in parallel)"
start core_chain  "core tests, drive over real sockets, memory budget"        core  sh -c 'make -j8 test && make wire && make membudget'
start ui_build    "ui test programs (compiled once per flavour, in parallel)" ui    make build/autosync build/uitests build/playtests build/screens
UI_BUILD_PID=$LASTPID
start sim_build   "virtual Switch (build)"                                    shells/switch-sim make build/sim
start hh_mac      "handheld app (Mac build), folder listing, game runner"                  shells/linux-sdl sh -c 'make >/dev/null && make build/children_test >/dev/null && ./build/children_test && clang++ -std=c++17 -I../../core/include -I. tests/gamerun_test.cpp ../../core/src/launch.cpp -o build/gamerun_test && ./build/gamerun_test'
SWITCH_CC=""
if [ "$MODE" != "quick" ] && [ -n "$DEVKITPRO" ]; then
  SWITCH_CC=switch_cc
  start switch_cc "Switch app, job and overlay (cross-compile)"               .     sh -c '(cd shells/switch-gui && make >/dev/null) && (cd shells/switch-sysmodule && make >/dev/null) && (cd shells/switch-overlay && make >/dev/null) && echo "app, job, overlay built"'
fi

# the UI test runs can begin as soon as their programs are built, while the rest is still compiling
wait "$UI_BUILD_PID"
start ui_sched    "ui scheduler tests"                                        ui    ./build/autosync
start ui_screens  "ui golden screens, text fit, controller-only walks"        ui    ./build/uitests tests/golden.txt build/ui-shots
start ui_play1    "ui play sessions, part 1 of 4 (start, wait, upload, release)" ui    env PLAY_PART=1/4 ./build/playtests
start ui_play2    "ui play sessions, part 2 of 4 (start, wait, upload, release)" ui    env PLAY_PART=2/4 ./build/playtests
start ui_play3    "ui play sessions, part 3 of 4 (start, wait, upload, release)" ui    env PLAY_PART=3/4 ./build/playtests
start ui_play4    "ui play sessions, part 4 of 4 (start, wait, upload, release)" ui    env PLAY_PART=4/4 ./build/playtests
start ui_shots    "ui screenshots"                                            ui    sh -c 'mkdir -p build/shots && ./build/screens build/shots >/dev/null'
start ui_headless "ui headless link (what the Switch job links)"              ui    make headless
wait

report core_chain ui_build sim_build hh_mac $SWITCH_CC ui_sched ui_screens ui_play1 ui_play2 ui_play3 ui_play4 ui_shots ui_headless

# ---- phase 2: the virtual Switch alone (it is timing based, and fails spuriously on a busy machine) ----
echo "== virtual Switch (real job on a strict libnx stand-in), alone"
start sim "virtual Switch scenarios (several at once)" shells/switch-sim ./build/sim
wait
report sim

# ---- phase 3: the container steps, one after another ----
if [ "$MODE" != "quick" ] && command -v docker >/dev/null 2>&1; then
  echo "== containers: the handheld app on arm64, and the virtual handheld"
  start hh_arm "handheld app on arm64 (container), two handhelds, both layouts" shells/linux-sdl sh -c 'sh build-arm64.sh >/dev/null && sh package.sh >/dev/null && sh tests/e2e.sh && echo "-- the same run in the Carryover layout" && LAYOUT=carryover sh tests/e2e.sh'
  wait
  report hh_arm
  start hh_sim "virtual handheld (launcher, virtual controller, X11 window, probe)" shells/linux-sdl sh tests/handheld-sim.sh
  wait
  report hh_sim
fi

if [ -d "${UPSTREAM_DIR:-$HOME/.cache/carryover-upstream}/.git" ]; then
  echo "== parity list: every entry from the Carryover we follow is marked"
  python3 tools/parity.py check || FAILED=1
fi

echo "== recipes match the drafts everywhere"
if sh tools/sync-recipes.sh check; then :; else FAILED=1; fi

TOTAL=$(( $(date +%s) - BEGIN ))
if [ "$FAILED" = "0" ]; then echo "all checks done (${TOTAL}s)"; rm -rf "$OUT"; exit 0; fi
echo "SOME CHECKS FAILED (${TOTAL}s); logs are in $OUT"
exit 1
