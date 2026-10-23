#!/usr/bin/env python3
"""mainui-exit.py MAINUI: drop the half-second sleep from MainUI's exit.

On leaving its main loop MainUI stops its Wi-Fi monitor (0x14f6f4 in the 0628
builds): it clears the monitor's run flag and callback, then usleep(500000)s
so the thread can notice. The thread is detached and sleeps up to 3 s per
pass, so the half second guarantees nothing; it checks the callback for NULL
before calling it, and exit takes the thread down. The sleep only delays
every game launch from the menu. Its `bl usleep` becomes a nop; the whole
function is matched, so a different build fails here instead."""
import sys

STOP = bytes.fromhex(
    "00482de904b08de2743602e3183040e30020a0e3002083e5"  # push; flag = 0
    "783602e3183040e30020a0e3002083e5"                  # callback = NULL
    "20010ae3070040e3"                                  # r0 = 500000
    "9c16fbeb"                                          # bl usleep
    "00f020e30088bde8"                                  # nop; pop
)
BL = STOP.index(bytes.fromhex("9c16fbeb"))
NOP = bytes.fromhex("00f020e3")

path = sys.argv[1]
data = open(path, "rb").read()
found = data.count(STOP)
if found != 1:
    sys.exit(f"{path}: Wi-Fi monitor stop {found} times, expected 1")
at = data.index(STOP) + BL
data = data[:at] + NOP + data[at + len(NOP):]
open(path, "wb").write(data)
