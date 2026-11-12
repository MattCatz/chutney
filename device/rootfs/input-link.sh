#!/bin/sh
# mdevd's, for each input event device: the buttons are /dev/input/keys and
# the vibrator /dev/input/rumble, whichever probed first.
dev=${MDEV##*/}
if [ "$ACTION" = remove ]; then
    for l in keys rumble; do
        [ "$(/bin/busybox readlink /dev/input/$l)" = "$dev" ] && /bin/busybox rm -f /dev/input/$l
    done
    exit 0
fi
read -r name < /sys/class/input/$dev/device/name || exit 0
case $name in
gpio-keys) link=keys ;;
gpio-vibrator) link=rumble ;;
*) exit 0 ;;
esac
/bin/busybox ln -sfn $dev /dev/input/$link
