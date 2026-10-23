#!/bin/sh
# Onion's shutdown (-r: reboot), called by runtime.sh's check_off_order,
# keymon, Tweaks and the scripts. Everything Onion's own did first (stop
# Onion's shutdown (-r: reboot). s6's poweroff and reboot return at once;
# the caller is held here until s6 stops it.
if [ "$1" = "-r" ] || [ "$(cat /tmp/deviceModel)" = 283 ]; then   # the Mini has no power-off
    @out@/bin/reboot
else
    @out@/bin/poweroff
fi
while :; do sleep 10; done
