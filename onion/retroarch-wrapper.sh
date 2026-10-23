#!/bin/sh
# runtime.sh passes a per-launch config (reset, forced state load) in
# RA_APPENDCONFIG, since the launcher scripts are read-only store files.
# The card's config is named outright: a RetroArch built without DINGUX
# looks for it under $HOME/.config/retroarch and without it runs on defaults.
# Each later layer wins, so a key set in the user's RetroArch/retroarch.cfg
# beats a menu change to it at the next launch.
# commands, saves in its own directories).
unset LD_LIBRARY_PATH LD_PRELOAD
[ -n "$RA_APPENDCONFIG" ] && set -- --appendconfig "$RA_APPENDCONFIG" "$@"
exec @exe@ --config /mnt/SDCARD/RetroArch/.retroarch/retroarch.cfg "$@"
