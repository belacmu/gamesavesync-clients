#!/bin/sh
# What changed in Carryover since the version we follow, and does our port still agree with it?
#   sh tools/upstream-check.sh            report only: what changed upstream in the paths we follow (fetches the newest upstream)
#   UPDATE_DB=1 sh tools/upstream-check.sh   also take upstream's game database (recipes/gamedb/games.tsv) if it differs
#   RUN=1 sh tools/upstream-check.sh      then rebuild our driver and run the ten Go tests against that version (runs upstream's code, and `go` downloads its modules)
# Environment: UPSTREAM_DIR (default ~/.cache/carryover-upstream), UPSTREAM_FETCH=0 (do not touch the network), UPSTREAM_REF (default: upstream's main), DIFF_SEEDS (default 200), CLI_SEEDS (default 60).
set -e
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
PIN="44597c5"                                  # the commit UPSTREAM.md says we follow
PIN_VERSION="0.8.2"                            # the release that commit belongs to (the changelog is read from the next section up)
DIR="${UPSTREAM_DIR:-$HOME/.cache/carryover-upstream}"
REF="${UPSTREAM_REF:-origin/main}"
PATHS="internal/cloudsync internal/library internal/app/appdir internal/core/profile.go internal/core/session.go internal/core/covers.go internal/stores/steamgrid internal/launcher internal/saves/ludusavi docs/architecture.md docs/how-it-works.md"

if [ ! -d "$DIR/.git" ]; then
  [ "${UPSTREAM_FETCH:-1}" = 0 ] && { echo "no upstream checkout at $DIR and UPSTREAM_FETCH=0"; exit 1; }
  echo "cloning upstream into $DIR ..."; git clone -q https://github.com/akfaiz/carryover "$DIR"
elif [ "${UPSTREAM_FETCH:-1}" != 0 ]; then
  git -C "$DIR" fetch -q --tags origin
fi
[ "$(git -C "$DIR" rev-parse --is-shallow-repository)" = true ] && [ "${UPSTREAM_FETCH:-1}" != 0 ] && git -C "$DIR" fetch -q --unshallow --tags origin 2>/dev/null || true
git -C "$DIR" rev-parse -q --verify "$REF" >/dev/null || REF=HEAD

echo "== following $PIN; upstream is at $(git -C "$DIR" describe --tags --always "$REF" 2>/dev/null) ($(git -C "$DIR" rev-parse --short "$REF"))"
if ! git -C "$DIR" cat-file -e "$PIN^{commit}" 2>/dev/null; then echo "the pinned commit is not in this checkout (a shallow clone?): run without UPSTREAM_FETCH=0"; exit 1; fi
echo "== what Carryover says is new since $PIN_VERSION (its CHANGELOG; each line is a question: do the Switch and the handheld need this too? see 'Keeping up' in UPSTREAM.md):"
git -C "$DIR" show "$REF:CHANGELOG.md" 2>/dev/null | awk -v pin="## [$PIN_VERSION]" 'index($0, pin) == 1 { exit } /^## \[/ { show = 1 } show' | grep -v '^$' | cut -c1-200 | sed 's/^/   /' | head -80
echo "== commits touching the paths we follow:"
git -C "$DIR" log --oneline "$PIN..$REF" -- $PATHS | sed 's/^/   /'
echo "== files changed:"
CHANGED="$(git -C "$DIR" diff --stat "$PIN" "$REF" -- $PATHS)"
if [ -z "$CHANGED" ]; then echo "   none: nothing we follow has changed"; else echo "$CHANGED" | sed 's/^/   /'; fi
echo "   (compare with the table in UPSTREAM.md: our file <- upstream files)"

# The game database (recipes/gamedb/games.tsv) is made from upstream's embedded Ludusavi index: say whether it would change (nothing is overwritten here).
TMPDB="$(mktemp)"
if git -C "$DIR" show "$REF:internal/saves/ludusavi/index.json.gz" > "$TMPDB.gz" 2>/dev/null && python3 "$ROOT/tools/build-gamedb.py" "$TMPDB.gz" "$TMPDB.tsv" >/dev/null 2>&1; then
  if cmp -s "$TMPDB.tsv" "$ROOT/recipes/gamedb/games.tsv"; then echo "== game database: the same as upstream's index"
  elif [ "${UPDATE_DB:-0}" = 1 ]; then cp "$TMPDB.tsv" "$ROOT/recipes/gamedb/games.tsv" && sh "$ROOT/tools/sync-recipes.sh" >/dev/null && echo "== game database: taken from upstream ($(wc -l < "$TMPDB.tsv" | tr -d ' ') games)"
  else echo "== game database: upstream's index differs ($(wc -l < "$TMPDB.tsv" | tr -d ' ') games, ours $(wc -l < "$ROOT/recipes/gamedb/games.tsv" | tr -d ' ')); to take it: UPDATE_DB=1 sh tools/upstream-check.sh"
  fi
else echo "== game database: could not read upstream's index"; fi
rm -f "$TMPDB" "$TMPDB.gz" "$TMPDB.tsv"
[ "${RUN:-0}" = 1 ] || { echo "== report only. RUN=1 sh tools/upstream-check.sh rebuilds our driver and runs the referee tests against $REF"; exit 0; }

echo "== checking out $REF in a scratch copy and running the referee"
WORK="$(mktemp -d /tmp/gss-upstream.XXXXXX)"
git -C "$DIR" worktree add -q --detach "$WORK/src" "$REF"
( cd core && mkdir -p build && clang++ -std=c++17 -O1 -g -Iinclude src/*.cpp tools/carryover/interop_driver.cpp ../shells/desktop/platform.cpp -o build/interop_driver -lz -lcurl )
cp core/tools/carryover/interop_test.go core/tools/carryover/switch_format_interop_test.go core/tools/carryover/differential_test.go core/tools/carryover/restore_interop_test.go core/tools/carryover/zstd_interop_test.go core/tools/carryover/multislot_interop_test.go "$WORK/src/internal/cloudsync/syncer/"
cp core/tools/carryover/library_interop_test.go core/tools/carryover/launch_interop_test.go core/tools/carryover/leftover_interop_test.go core/tools/carryover/devices_interop_test.go "$WORK/src/internal/core/"
cp core/tools/carryover/rclone_interop_test.go "$WORK/src/internal/cloudsync/cloud/"
cp core/tools/carryover/cli_interop_test.go "$WORK/src/"   # Carryover's command line is in the main package
export GSS_INTEROP_BIN="$ROOT/core/build/interop_driver" GSS_RECIPE="$ROOT/recipes/draft/stardew-valley.v1.json" GSS_DIFF_SEEDS="${DIFF_SEEDS:-200}" GSS_CLI_SEEDS="${CLI_SEEDS:-60}"
status=0
# Four packages, at the same time; each one's output is printed whole, in order.
( cd "$WORK/src" || exit 1
  go test -count=1 ./internal/cloudsync/syncer -run 'TestInteropWithGSS|TestSwitchFormatWithPC|TestDifferentialWithGSS|TestDifferentialDeleteCloudWithGSS|TestRestoreInteropWithGSS|TestZstdInteropWithGSS|TestMultiSlotInteropWithGSS' > "$WORK/go0.log" 2>&1 & p0=$!
  go test -count=1 ./internal/core -run 'TestLibraryInteropWithGSS|TestLibraryMergeInteropWithGSS|TestCoverDeltaInteropWithGSS|TestLaunchInteropWithGSS|TestLeftoverInteropWithGSS|TestDevicesInteropWithGSS|TestSlotsInteropWithGSS' > "$WORK/go1.log" 2>&1 & p1=$!
  go test -count=1 ./internal/cloudsync/cloud -run TestRcloneConfInteropWithGSS > "$WORK/go2.log" 2>&1 & p2=$!
  go test -count=1 . -run TestCLIInteropWithGSS > "$WORK/go3.log" 2>&1 & p3=$!
  bad=0
  wait $p0 || bad=1
  wait $p1 || bad=1
  wait $p2 || bad=1
  wait $p3 || bad=1
  cat "$WORK/go0.log" "$WORK/go1.log" "$WORK/go2.log" "$WORK/go3.log"
  exit $bad ) || status=1
# Fresh fixture cases from that version's engine, read by our core (fixtures/README.md)
if [ $status = 0 ]; then
  cp fixtures/generate_fixtures_test.go "$WORK/src/internal/cloudsync/syncer/"
  ( cd "$WORK/src" && GSS_FIXTURE_OUT="$WORK/fixtures" go test -count=1 ./internal/cloudsync/syncer -run TestGenerateFixtures ) && ( cd core && GSS_FIXTURE_DIR="$WORK/fixtures" make -j8 test > "$WORK/fixtures-run.txt" 2>&1; grep -E "FAIL|shared fixtures|checks," "$WORK/fixtures-run.txt"; grep -q " 0 failed" "$WORK/fixtures-run.txt" || { echo "the core tests against those fixtures did not finish cleanly; the end of their output:"; tail -30 "$WORK/fixtures-run.txt"; false; } ) || status=1
fi
git -C "$DIR" worktree remove --force "$WORK/src" 2>/dev/null || true
if [ $status = 0 ]; then echo "== PASS: our port agrees with $REF. Update PIN in this script and the pin in UPSTREAM.md."; else echo "== FAIL: read the first disagreement above: it says what Carryover now does differently (or what we got wrong)."; fi
exit $status
