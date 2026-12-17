#!/bin/sh
# Copies the newest Switch builds into dist/switch (run after the three `make` steps; check-all.sh builds them).
set -e
cd "$(dirname "$0")/.."
sh tools/sync-recipes.sh check || { echo "run: sh tools/sync-recipes.sh, then rebuild the Switch app (it embeds its recipes)"; exit 1; }
# A Switch build older than the shared sources would ship old behaviour (the makefiles do not always notice changes in core/ and ui/).
for built in shells/switch-gui/GameSaveSync.nro shells/switch-sysmodule/gss-sysmodule.nsp; do
  if [ -n "$(find core/src core/include ui/src ui/include shells/switch-gui/source shells/switch-sysmodule/source -newer "$built" \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \) 2>/dev/null | head -1)" ]; then
    echo "$built is older than the sources. Rebuild first: (cd shells/switch-gui && make clean && make); (cd shells/switch-sysmodule && make clean && make)"; exit 1
  fi
done
cp shells/switch-gui/GameSaveSync.nro dist/switch/GameSaveSync.nro
cp shells/switch-sysmodule/gss-sysmodule.nsp dist/switch/sysmodule/atmosphere/contents/4200000000475353/exefs.nsp
# lets the sysmodules overlay stop and start the job, so a new one can be loaded without restarting the console
cp shells/switch-sysmodule/toolbox.json dist/switch/sysmodule/atmosphere/contents/4200000000475353/toolbox.json
OVL=shells/switch-overlay/GameSaveSync.ovl
[ -f "$OVL" ] && cp "$OVL" dist/switch/overlay/switch/.overlays/GameSaveSync.ovl
echo "dist/switch refreshed"
