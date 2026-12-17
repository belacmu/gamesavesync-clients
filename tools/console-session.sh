#!/bin/sh
# One command for a Switch session over FTP (Sphaira's FTP server).  Usage:
#   sh tools/console-session.sh push     upload the newest app, job and overlay (run package-switch.sh first)
#   sh tools/console-session.sh check    download the logs and print a PASS / FAIL / NOT SEEN checklist
# Set SWITCH_IP (default 192.168.0.12) and SWITCH_PORT (default 5000). The console must be on with FTP started.
cd "$(dirname "$0")/.."
IP="${SWITCH_IP:-192.168.0.12}"; PORT="${SWITCH_PORT:-5000}"; AUTH=""
# sys-ftpsrv (the background FTP server, started from the Ultrahand overlay): its login and port are in private/switch-ftp.conf. Set SWITCH_FTP=sphaira to use Sphaira's own FTP (anonymous, port 5000) instead.
if [ "${SWITCH_FTP:-}" != "sphaira" ] && [ -f private/switch-ftp.conf ]; then
  . private/switch-ftp.conf
  PORT="${SWITCH_PORT:-$SWITCH_FTP_PORT}"; AUTH="--user $SWITCH_FTP_USER:$SWITCH_FTP_PASS"
fi
URL="ftp://$IP:$PORT"
OUT="${OUT:-/tmp/gss-console}"; mkdir -p "$OUT"
up() { curl -s $AUTH --ftp-create-dirs --connect-timeout 8 -T "$1" "$URL$2" && echo "uploaded $2" || { echo "FAILED to upload $2 (is the FTP server running?)"; exit 1; }; }
get() { curl -s $AUTH --connect-timeout 8 -o "$OUT/$2" "$URL/config/GameSaveSync/$1" && [ -s "$OUT/$2" ]; }
case "$1" in
push)
  up dist/switch/GameSaveSync.nro /switch/GameSaveSync/GameSaveSync.nro
  up dist/switch/sysmodule/atmosphere/contents/4200000000475353/exefs.nsp /atmosphere/contents/4200000000475353/exefs.nsp
  up dist/switch/sysmodule/atmosphere/contents/4200000000475353/toolbox.json /atmosphere/contents/4200000000475353/toolbox.json
  [ -f dist/switch/overlay/switch/.overlays/GameSaveSync.ovl ] && up dist/switch/overlay/switch/.overlays/GameSaveSync.ovl /switch/.overlays/GameSaveSync.ovl
  echo "Now reboot the console (so the new job loads), wait about two minutes at the HOME menu, then run:  sh tools/console-session.sh check" ;;
check)
  rm -f "$OUT"/*
  for f in log-job.txt log-app.txt status.json alive.txt diagnostics.txt selftest.txt activity.txt; do get "$f" "$f" || echo "(no $f on the console)"; done
  J="$OUT/log-job.txt"; A="$OUT/log-app.txt"
  has() { [ -f "$1" ] && grep -q "$2" "$1"; }
  line() { if has "$2" "$3"; then echo "PASS      $1"; else echo "NOT SEEN  $1"; fi; }
  line "job started (this build)"                         "$J" "background job started"
  line "job waited for the HOME menu"                     "$J" "home menu is up"
  line "job saw the network"                              "$J" "network is connected"
  line "job reached Google (TLS handshake)"               "$J" "TLS handshake ok"
  line "job mounted the real save"                        "$J" "mounted for user"
  line "job uploaded or found everything in sync"         "$J" "Uploaded\|in sync\|Already in sync"
  line "the app quit cleanly back to Sphaira"             "$A" "app exited cleanly"
  if has "$J" "RULE\|failed (0x"; then echo "LOOK AT    errors in the job log:"; grep "failed (0x\|could not" "$J" | tail -8; fi
  [ -f "$OUT/selftest.txt" ] && { echo; echo "--- self-check (from the overlay or the app: Settings > More settings > Run a self-check) ---"; cat "$OUT/selftest.txt"; }
  [ -f "$OUT/activity.txt" ] && { echo; echo "--- recent activity ---"; tail -8 "$OUT/activity.txt"; }
  [ -f "$OUT/alive.txt" ] && echo "heartbeat: $(cat "$OUT/alive.txt") (now $(date +%s))"
  echo "Logs saved in $OUT. Send log-job.txt and log-app.txt if anything is NOT SEEN or LOOK AT." ;;
*) echo "usage: sh tools/console-session.sh push|check"; exit 2 ;;
esac
