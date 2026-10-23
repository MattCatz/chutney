#!/bin/sh
# What MainUI's Wi-Fi switch and network list run in place of killall,
# wpa_supplicant, udhcpc and axp_test (patched into its binary,
# onion/miyoo-blobs): each brings the matching s6 service up or down.
#   net wifi on|off    the chip, and with it everything that runs on it
#   net wpa up|down    wpa_supplicant (down then up rereads its config)
#   net dhcp up|down   udhcpc
case "$1" in
wifi) s=wifi ;;
wpa) s=wpa_supplicant ;;
dhcp) s=udhcpc ;;
*) echo "usage: net wifi|wpa|dhcp on|off|up|down" >&2; exit 1 ;;
esac
case "$2" in
on | up) exec /bin/s6-rc -b -u change $s ;;
off | down) exec /bin/s6-rc -b -d change $s ;;
*) echo "usage: net wifi|wpa|dhcp on|off|up|down" >&2; exit 1 ;;
esac
