FROM ubuntu:22.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends libsdl2-2.0-0 ca-certificates xvfb xdotool x11-utils >/dev/null && rm -rf /var/lib/apt/lists/*
