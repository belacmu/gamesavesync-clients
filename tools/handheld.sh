#!/bin/sh
# Drives the RG34XX SP (BaseOS + NextUI) over USB adb: press buttons in ANY program (NextUI, a game, GameSaveSync) and look at the screen.
#   sh tools/handheld.sh start                 builds the helper if needed, puts it in the handheld's RAM (/tmp, gone at reboot) and starts it
#   sh tools/handheld.sh press down down a     buttons: a b x y l1 r1 l2 r2 select start menu up down left right  (a number after a name is the hold in ms)
#   sh tools/handheld.sh shot out.png          the screen as a PNG
# Why a helper: writing into the real controller's /dev/input/event1 is dropped, so the helper makes a virtual controller (uinput) and presses that.
# Nothing is written to the card. Needs Docker (the gss-handheld-build image) once, to build the helper for arm64.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
BIN="${TMPDIR:-/tmp}/rgvpad-arm64"
case "$1" in
  start)
    if [ ! -x "$BIN" ]; then
      D="$(mktemp -d)"; cp "$HERE/handheld/rgvpad.c" "$D/"
      printf 'FROM gss-handheld-build:latest\nCOPY rgvpad.c /w/rgvpad.c\nRUN gcc -O2 -static -o /w/rgvpad /w/rgvpad.c\n' > "$D/Dockerfile"
      docker build -q -t rgvpad-build "$D" >/dev/null
      ID="$(docker create rgvpad-build)"; docker cp "$ID:/w/rgvpad" "$BIN"; docker rm "$ID" >/dev/null; rm -rf "$D"
    fi
    adb push "$BIN" /tmp/rgvpad >/dev/null
    adb shell 'pidof rgvpad >/dev/null || { chmod +x /tmp/rgvpad; nohup /tmp/rgvpad >/tmp/rgvpad.log 2>&1 & sleep 1; }; cat /tmp/rgvpad.log' ;;
  press)
    shift
    while [ $# -gt 0 ]; do
      b="$1"; shift; hold=120
      case "$1" in [0-9]*) hold="$1"; shift ;; esac
      adb shell "echo '$b $hold' > /tmp/rgvpad.fifo"; sleep 0.45
    done ;;
  shot)
    adb exec-out 'cat /dev/fb0' | python3 -c '
import sys,zlib,struct
raw=sys.stdin.buffer.read(); W,H=720,480; buf=raw[:W*H*4]
out=bytearray(W*H*3); out[0::3]=buf[2::4]; out[1::3]=buf[1::4]; out[2::3]=buf[0::4]
rows=b"".join(b"\x00"+bytes(out[y*W*3:(y+1)*W*3]) for y in range(H))
ch=lambda t,d: struct.pack(">I",len(d))+t+d+struct.pack(">I",zlib.crc32(t+d))
open(sys.argv[1],"wb").write(b"\x89PNG\r\n\x1a\n"+ch(b"IHDR",struct.pack(">IIBBBBB",W,H,8,2,0,0,0))+ch(b"IDAT",zlib.compress(rows))+ch(b"IEND",b""))' "$2" ;;
  *) echo "usage: sh tools/handheld.sh start | press <button>... | shot <file.png>"; exit 1 ;;
esac
