#!/bin/bash
# `docker run` without bind mounts (they can hang Docker Desktop on a Mac, for every container).
# Same arguments as `docker run --rm ... -v HOST:CONTAINER[:ro] ... IMAGE COMMAND...`: the -v folders are copied into a fresh container with
# `docker cp`, the command runs, and the folders that were not read-only are copied back out afterwards (shorter host paths first, so a folder
# inside another one wins). Exit status is the command's. Every docker call is bounded by DOCKRUN_TIMEOUT seconds (default 900).
set -u
LIMIT="${DOCKRUN_TIMEOUT:-900}"
d() { perl -e 'alarm shift; exec @ARGV' "$LIMIT" docker "$@"; }
opts=(); vols=(); image=""; cmd=()
while [ $# -gt 0 ]; do
  case "$1" in
    --rm) shift ;;
    -v) vols+=("$2"); shift 2 ;;
    -e|--platform|-w|--workdir|--entrypoint|-u|--user|--name) opts+=("$1" "$2"); shift 2 ;;
    -*) opts+=("$1"); shift ;;
    *) image="$1"; shift; cmd=("$@"); break ;;
  esac
done
ID=$(d create ${opts[@]+"${opts[@]}"} "$image" ${cmd[@]+"${cmd[@]}"}) || exit 125
trap 'docker rm -f "$ID" >/dev/null 2>&1' EXIT
outs=()
for v in ${vols[@]+"${vols[@]}"}; do
  src="${v%%:*}"; rest="${v#*:}"; dst="${rest%%:*}"; mode=""; [ "$rest" != "$dst" ] && mode="${rest#*:}"
  d cp "$src/." "$ID:$dst" >/dev/null || exit 125
  [ "$mode" = "ro" ] || outs+=("${#src}"$'\t'"$src"$'\t'"$dst")
done
d start -a "$ID"
status=$?
# Tab-separated, so a host path with a space is kept whole. Copy errors are shown, not hidden. (Files deleted in the container are not deleted on the host.)
while IFS=$'\t' read -r _ src dst; do
  [ -n "$src" ] && ! d cp "$ID:$dst/." "$src/" >/dev/null && echo "dockrun: could not copy $dst back to $src" >&2
done < <(printf '%s\n' ${outs[@]+"${outs[@]}"} | sort -n)
exit $status
