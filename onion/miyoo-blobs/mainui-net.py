#!/usr/bin/env python3
"""mainui-net.py MAINUI: point MainUI's Wi-Fi commands at s6.

MainUI's Wi-Fi switch and network list run system() commands that power the
chip, start wpa_supplicant and udhcpc, and killall them. Under chutney s6
runs those (onion/services), so each command becomes the same-length `net`
call (onion/runtime/net.sh) that brings the service up or down, padded with
spaces. Each must appear exactly as often as in the 0628 builds. MainUI's
stock access-point mode is left alone: it signals wpa_supplicant and udhcpc
by PID (kill(2)), which no string can redirect (services.md, TODO)."""
import sys

PATCHES = [  # (command, replacement, occurrences)
    (b"/customer/app/axp_test wifion", b"net wifi on", 2),
    (b"/customer/app/axp_test wifioff", b"net wifi off", 1),
    (b"killall -15 wpa_supplicant", b"net wpa down", 1),
    (b"killall -15 udhcpc", b"net dhcp down", 1),
    (b"wpa_supplicant -B -D nl80211 -iwlan0 -c /appconfigs/wpa_supplicant.conf", b"net wpa up", 2),
    (b"udhcpc -i wlan0 -s /etc/init.d/udhcpc.script &", b"net dhcp up &", 2),
    # MainUI's own battery read, by the stock path
    (b"/customer/app/axp_test > /tmp/.axp_result", b"axp_test > /tmp/.axp_result", 1),
]

path = sys.argv[1]
data = open(path, "rb").read()
for old, new, n in PATCHES:
    found = data.count(old + b"\0")
    if found != n:
        sys.exit(f"{path}: {old.decode()!r} {found} times, expected {n}")
    data = data.replace(old + b"\0", new.ljust(len(old)) + b"\0")
open(path, "wb").write(data)
