#!/bin/sh
# The card's config is named outright: a RetroArch built without DINGUX
# looks for it under $HOME/.config/retroarch and without it runs on defaults.
# Each later layer wins, so a key set in the user's RetroArch/retroarch.cfg
# beats a menu change to it at the next launch.
unset LD_LIBRARY_PATH LD_PRELOAD
user=/mnt/SDCARD/RetroArch/retroarch.cfg
cfg=@cfg@
[ -f "$user" ] && cfg="$cfg|$user"
[ -n "$RA_APPENDCONFIG" ] && cfg="$cfg|$RA_APPENDCONFIG"
exec @exe@ --config /mnt/SDCARD/RetroArch/.retroarch/retroarch.cfg --appendconfig "$cfg" "$@"
