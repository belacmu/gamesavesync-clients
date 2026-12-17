#!/bin/sh
# The recipes in recipes/draft are the one source. Everything that ships a copy gets it from here, and `check` fails when a copy has drifted (a Switch that ships an
# older Stardew recipe than the handheld puts the same game in a different group).
#   sh tools/sync-recipes.sh          copy the drafts to every place that ships them
#   sh tools/sync-recipes.sh check    only compare; exit 1 and say which copy differs
cd "$(dirname "$0")/.."
mode="${1:-copy}"
bad=0
for draft in recipes/draft/*.v1.json; do
  id="$(basename "$draft" .v1.json)"
  for copy in "shells/switch-gui/romfs/recipes/$id.json" "dist/nextui/GameSaveSync.pak/app/recipes/$id.json"; do
    [ "$mode" = check ] && [ ! -d "$(dirname "$copy")" ] && continue   # a package that has not been built yet
    if [ "$mode" = check ]; then
      cmp -s "$draft" "$copy" || { echo "DIFFERS: $copy is not recipes/draft/$id.v1.json"; bad=1; }
    else
      mkdir -p "$(dirname "$copy")"; cp "$draft" "$copy"
    fi
  done
done
# the game database ships next to the recipes
db=recipes/gamedb/games.tsv
for copy in shells/switch-gui/romfs/recipes/games.tsv dist/nextui/GameSaveSync.pak/app/recipes/games.tsv; do
  if [ "$mode" = check ]; then
    [ ! -d "$(dirname "$copy")" ] && continue
    cmp -s "$db" "$copy" || { echo "DIFFERS: $copy is not $db"; bad=1; }
  else
    mkdir -p "$(dirname "$copy")"; cp "$db" "$copy"
  fi
done
[ "$mode" = check ] && { [ $bad = 0 ] && echo "shipped recipes match the drafts"; exit $bad; }
echo "recipes copied from recipes/draft"
