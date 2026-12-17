#!/bin/sh
# Before building or changing anything a person sees or a behaviour they rely on: how does Carryover do it?
#   sh tools/upstream-lookup.sh launch        every place upstream's UI, services, docs and notes mention "launch"
#   sh tools/upstream-lookup.sh -f launch     ... and print the matching UI files (first 70 lines each)
#   UPSTREAM_REF=origin/main sh tools/upstream-lookup.sh launch    the newest upstream instead of the version we follow
# Reads the upstream checkout that tools/upstream-check.sh keeps (UPSTREAM_DIR, default ~/.cache/carryover-upstream), at the commit UPSTREAM.md says we follow.
DIR="${UPSTREAM_DIR:-$HOME/.cache/carryover-upstream}"
PIN=$(sed -n 's/^PIN="\([0-9a-f]*\)".*/\1/p' "$(dirname "$0")/upstream-check.sh" | head -1)
REF="${UPSTREAM_REF:-$PIN}"
FULL=0; [ "$1" = "-f" ] && { FULL=1; shift; }
WORD="$1"; [ -z "$WORD" ] && { echo "usage: sh tools/upstream-lookup.sh [-f] <word>"; exit 2; }
[ -d "$DIR/.git" ] || { echo "cloning upstream into $DIR ..."; git clone -q https://github.com/akfaiz/carryover "$DIR" || exit 1; }
git -C "$DIR" cat-file -e "$REF^{commit}" 2>/dev/null || { echo "$REF is not in the checkout: run  sh tools/upstream-check.sh  first (it fetches)"; exit 1; }
echo "upstream at $REF ($(git -C "$DIR" describe --tags --always "$REF" 2>/dev/null))"
g() { git -C "$DIR" grep -n -i -I "$WORD" "$REF" -- "$@" 2>/dev/null | sed "s/^$REF://" | cut -c1-230 | head -${N:-40}; }
echo; echo "== pages and components (what a person sees)";  N=40 g 'ui/pages' 'ui/components' ':!*_test.go'
echo; echo "== services (what the apps share)";             N=20 g 'services' ':!*_test.go'
echo; echo "== docs and notes (the intent)";                N=20 g 'docs' 'CLAUDE.md' 'ui/CLAUDE.md' 'internal/cloudsync/CLAUDE.md' 'README.md'
echo; echo "== changelog";                                  N=10 g 'CHANGELOG.md'
if [ $FULL = 1 ]; then
  for f in $(git -C "$DIR" grep -l -i -I "$WORD" "$REF" -- 'ui/pages' ':!*_test.go' | sed "s/^$REF://" | head -3); do echo; echo "---- $f"; git -C "$DIR" show "$REF:$f" | sed -n 1,70p; done
fi
exit 0
