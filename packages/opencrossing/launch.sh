#!/bin/sh
# The disc image goes in rom/ (USA, GAFE01: .iso, .gcm or .ciso).
DIR=/mnt/SDCARD/App/AnimalCrossing
cd "$DIR" || exit 1
mkdir -p rom save
unset LD_LIBRARY_PATH LD_PRELOAD
export HOME="$DIR"
# first run: the window is the whole panel; the renderer draws PC_SOFT_SIZE
# and SDL scales it up
[ -f settings.ini ] || printf '[Graphics]\nfullscreen = 2\nvsync = 0\nmsaa = 0\n[Performance]\nfps_target = 6\n' > settings.ini
export PC_SOFT_SIZE=320x240 PC_SOFT_STATS=1
{ echo performance > /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor; } 2> /dev/null
exec @exe@ > log.txt 2>&1
