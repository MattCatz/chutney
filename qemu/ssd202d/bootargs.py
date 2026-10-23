# bootargs.py NOR: print bootargs from the U-Boot environment in a NOR image,
# the 4 KiB sector at 0x5f000 (the end of BOOT). A bad CRC is an error here;
# U-Boot would fall back to its built-in environment.
import struct
import sys
import zlib

ENV_OFFSET, ENV_SIZE = 0x5f000, 0x1000

with open(sys.argv[1], "rb") as f:
    f.seek(ENV_OFFSET)
    env = f.read(ENV_SIZE)
crc, data = struct.unpack("<I", env[:4])[0], env[4:]
if zlib.crc32(data) != crc:
    sys.exit(f"{sys.argv[1]}: U-Boot environment CRC mismatch")
for entry in data.split(b"\0"):
    if entry.startswith(b"bootargs="):
        print(entry[len(b"bootargs="):].decode())
        break
else:
    sys.exit(f"{sys.argv[1]}: no bootargs in the U-Boot environment")
