# dmesg.py RAM: print the kernel log (Linux 4.9's struct printk_log records)
# in a dump of guest RAM. A buffer that has wrapped has lost the "Booting
# Linux" record and is reported as an error.
import struct
import sys

HDR = struct.Struct("<QHHHBB")   # ts_nsec, len, text_len, dict_len, facility, flags:5 level:3
FIRST = b"Booting Linux on physical CPU"


def records(ram, pos):
    while pos + HDR.size <= len(ram):
        ts, length, text_len, dict_len, _, _ = HDR.unpack_from(ram, pos)
        if length == 0 or HDR.size + text_len + dict_len > length:
            return
        yield ts, ram[pos + HDR.size:pos + HDR.size + text_len]
        pos += length


with open(sys.argv[1], "rb") as f:
    ram = f.read()

# The string also sits in other memory (the console's line buffer); the
# log is the candidate with the longest walk.
best = []
i = ram.find(FIRST)
while i >= 0:
    if i >= HDR.size:
        walk = list(records(ram, i - HDR.size))
        if walk and walk[0][1].startswith(FIRST) and len(walk) > len(best):
            best = walk
    i = ram.find(FIRST, i + 1)
if not best:
    sys.exit(f"{sys.argv[1]}: no kernel log starting at \"{FIRST.decode()}\"")

for ts, text in best:
    stamp = "[%5d.%06d] " % (ts // 1000000000, ts % 1000000000 // 1000)
    for line in text.decode(errors="replace").split("\n"):
        print(stamp + line)
