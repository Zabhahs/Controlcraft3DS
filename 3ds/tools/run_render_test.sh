#!/bin/sh
# Builds and runs the host render test (MSYS2 shell, host gcc - not devkitARM).
# Needs tools/out/font.bin (Minecraft's ascii.png as 2048 bytes of 1bpp).
set -e
cd "$(dirname "$0")/.."
mkdir -p tools/out
gcc -O1 -g -Wall -Wextra -o tools/out/render_test.exe tools/render_test.c source/ui.c source/cache.c source/led.c -lm
./tools/out/render_test.exe tools/out/font.bin tools/out
