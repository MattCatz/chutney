#!/bin/sh
# The game data is built from the ROM on first start (Roms/N64/, or rom.z64
# in data/).
DIR=/mnt/SDCARD/App/OcarinaOfTime
cd "$DIR" || exit 1
mkdir -p data
echo "$(date) $0 $*" > data/launch.log
unset LD_LIBRARY_PATH LD_PRELOAD
export OOT_DATA="$DIR/data" HOME="$DIR"
# chutney_drm scans the panel upright; the game's own 180 degree turn is for
# Miyoo's SDL
export OOT_ROTATE=0
# the kit sets the clock by writing the CPU PLL through /dev/mem
export OOT_CPUCLOCK=0
# frames at the game's 320x240 (oot-gfx/gfx_sdl12.c), textures sampled
# nearest; the 2D engine's scale to the panel does the filtering
export OOT_MIYOO_NATIVE=1 OOT_BILINEAR=0 SDL12COMPAT_SCALE_METHOD=linear
# the renderer splits each frame across both cores
{ echo performance > /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor; } 2> /dev/null
CPU1=/sys/devices/system/cpu/cpu1/online
[ -f "$CPU1" ] && [ "$(cat "$CPU1" 2> /dev/null)" = 0 ] && { echo 1 > "$CPU1"; } 2> /dev/null
exec @exe@
