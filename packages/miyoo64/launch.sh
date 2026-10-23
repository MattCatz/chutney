#!/bin/sh
# assets.bin is built from the ROM on first start (Roms/N64/, or rom.z64 in
# the folder).
DIR=/mnt/SDCARD/App/MarioKart64
cd "$DIR" || exit 1
mkdir -p data
echo "$(date) $0 $*" > data/launch.log
unset LD_LIBRARY_PATH LD_PRELOAD
export MK64_DATA="$DIR" HOME="$DIR"
# chutney_drm scans the panel upright; the game's own 180 degree turn is for
# Miyoo's SDL
export MK64_ROTATE=0
export SDL_AUDIODRIVER=dsp
# frames at the game's 320x240 (mk64-native-present.patch), scaled to the
# panel by the 2D engine, nearest neighbour
export MK64_MIYOO_NATIVE=1 SDL12COMPAT_SCALE_METHOD=nearest
# the renderer splits each frame across both cores
{ echo performance > /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor; } 2> /dev/null
CPU1=/sys/devices/system/cpu/cpu1/online
[ -f "$CPU1" ] && [ "$(cat "$CPU1" 2> /dev/null)" = 0 ] && { echo 1 > "$CPU1"; } 2> /dev/null
exec @exe@
