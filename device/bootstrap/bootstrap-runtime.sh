#!/bin/sh
# The stock init (/customer/main) runs this in a loop. If the store is
# unusable, run the OEM UI; the next pass retries the store.
sysdir=/mnt/SDCARD/.tmp_update
sh "$sysdir/startup/nix.sh"
if grep -q " /mnt/SDCARD/nix " /proc/mounts && [ -x "$sysdir/bin/nsrun" ] \
    && "$sysdir/bin/nsrun" /mnt/SDCARD/nix /bin/sh -c '[ -f /nix/profile/share/chutney/runtime.sh ]'; then
    exec "$sysdir/bin/nsrun" /mnt/SDCARD/nix /bin/sh /nix/profile/share/chutney/runtime.sh "$@"
fi
export LD_LIBRARY_PATH=/lib:/config/lib:/customer/lib
pgrep audioserver > /dev/null || /customer/app/audioserver $(expr 57 \* $(/customer/app/jsonval vol) / 20 - 60) &
pgrep keymon > /dev/null || /customer/app/keymon &
cd /customer/app && LD_PRELOAD=/customer/lib/libpadsp.so ./MainUI
