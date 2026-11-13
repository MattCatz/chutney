#!/bin/sh
# covers' GC platform: $1 is the disc image under Roms/GC. Settings, save and
# log stay in the app's folder, so nothing is written next to the ROMs.
DIR=/mnt/SDCARD/App/AnimalCrossing
mkdir -p "$DIR/save" || exit 1
cd "$DIR" || exit 1
unset LD_LIBRARY_PATH LD_PRELOAD
export HOME="$DIR" AC_DISC="$1"
# first run: the window is the whole panel; the renderer draws PC_SOFT_SIZE
# and SDL scales it up
[ -f settings.ini ] || printf '[Graphics]\nfullscreen = 2\nvsync = 0\nmsaa = 0\n[Performance]\nfps_target = 6\n' > settings.ini
export PC_SOFT_SIZE=320x240 PC_SOFT_STATS=1
{ echo performance > /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor; } 2> /dev/null
exec @exe@ > log.txt 2>&1
