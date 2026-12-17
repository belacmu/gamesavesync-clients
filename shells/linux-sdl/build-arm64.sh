#!/bin/sh
# Builds the Linux handheld app for 64-bit ARM inside an Ubuntu 22.04 (glibc 2.35, matches BaseOS) container.
# No bind mounts (they can hang Docker on a Mac): the sources are copied into the image with `docker build`, the result comes out with `docker cp`.
# SDL2 is linked dynamically (the device has its own, matched to its screen and controls); libcurl and its libraries are copied
# next to the program in lib/ (the program finds them through its rpath) so the device does not need them.
# Usage: sh build-arm64.sh   -> build-arm64/gss-handheld and build-arm64/lib/
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="$HERE/build-arm64"
CTX="$(mktemp -d)"
trap 'rm -rf "$CTX"' EXIT
mkdir -p "$CTX/shells/linux-sdl" "$CTX/shells" "$OUT"
cp -R "$ROOT/core" "$CTX/core"; rm -rf "$CTX/core/tests"
cp -R "$ROOT/ui" "$CTX/ui"; rm -rf "$CTX/ui/build" "$CTX/ui/tests"
cp -R "$ROOT/shells/desktop" "$CTX/shells/desktop"; rm -rf "$CTX/shells/desktop/build" "$CTX/shells/desktop/build-linux-arm64"
[ -d "$ROOT/shells/common" ] && cp -R "$ROOT/shells/common" "$CTX/shells/common"
cp "$HERE/main.cpp" "$HERE/gamerun.hpp" "$CTX/shells/linux-sdl/"
cat > "$CTX/Dockerfile" <<'D'
FROM ubuntu:22.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends build-essential libsdl2-dev libcurl4-openssl-dev zlib1g-dev ca-certificates >/dev/null
COPY . /src
WORKDIR /src/shells/linux-sdl
RUN g++ -std=c++17 -O2 -Wall -I/src/ui/include -I/src/core/include -I/src/ui/src $(sdl2-config --cflags) \
      main.cpp ../desktop/platform.cpp /src/ui/src/*.cpp /src/core/src/*.cpp \
      -o /out-gss-handheld $(sdl2-config --libs) -lcurl -lz -pthread -static-libstdc++ -static-libgcc -Wl,--disable-new-dtags -Wl,-rpath,'$ORIGIN/lib'
RUN mkdir -p /out-lib && CURL=$(ldd /out-gss-handheld | awk '/libcurl/ {print $3}') && cp -L "$CURL" /out-lib/ && \
    ldd "$CURL" | awk '/=> \// {print $3}' | grep -v -E '/(libc|libm|libdl|libpthread|librt|libresolv|libutil|libgcc_s|libstdc\+\+)[-.]' | while read lib; do cp -L "$lib" /out-lib/; done; \
    ldd /out-gss-handheld > /out-ldd.txt
D
docker build -q --platform linux/arm64 -t gss-handheld-build "$CTX" >/dev/null
ID=$(docker create --platform linux/arm64 gss-handheld-build)
rm -rf "$OUT/lib"
docker cp "$ID:/out-gss-handheld" "$OUT/gss-handheld"
docker cp "$ID:/out-lib" "$OUT/lib"
docker cp "$ID:/out-ldd.txt" "$OUT/ldd.txt"
docker rm "$ID" >/dev/null
echo "built: $OUT/gss-handheld"
