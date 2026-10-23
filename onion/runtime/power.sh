#!/bin/sh
# reboot, poweroff and halt. Under the rootfs, s6-linux-init's: its PID 1
# reads busybox's signals differently (USR1 poweroff, USR2 halt, TERM
# ignored).
s6=/etc/s6-linux-init/current/bin/${0##*/}
[ -x "$s6" ] && exec "$s6" "$@"
exec "/sbin/${0##*/}" "$@"
