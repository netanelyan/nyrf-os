#!/bin/sh
# Build Outbound for the development machine, to work on the renderer and
# the simulation without booting nyrf: ./host/build.sh OUT.exe, from
# userland/apps/outbound. Then e.g.
#   OUT.exe --car f40 --road open --seconds 8 --autopilot --shot frame.png
cd "$(dirname "$0")/.." || exit 1
clang -O2 -g -Wall -Wextra -Wno-unused-parameter -Ihost -I../../include -o "${1:-outbound_host.exe}" ./*.c host/gui_host.c
