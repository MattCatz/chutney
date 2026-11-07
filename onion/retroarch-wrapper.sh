#!/bin/sh
# The card's config is named outright: a RetroArch built without DINGUX
# looks for it under $HOME/.config/retroarch and without it runs on defaults.
# Each later layer wins, so a key set in the user's RetroArch/retroarch.cfg
# beats a menu change to it at the next launch.
# commands, saves in its own directories). @cfg@, this build's settings, is
# appended on every launch, over whatever the card's file says; after it
# the per-launch config covers --run passes in RA_APPENDCONFIG (a reset).
unset LD_LIBRARY_PATH LD_PRELOAD
cfg=@cfg@
[ -n "$RA_APPENDCONFIG" ] && cfg="$cfg|$RA_APPENDCONFIG"
exec @exe@ --config /mnt/SDCARD/RetroArch/.retroarch/retroarch.cfg --appendconfig "$cfg" "$@"
