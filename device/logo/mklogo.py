#!/usr/bin/env python3
"""Build the LOGO partition (mtd3) that U-Boot's bootlogo reads.
usage: mklogo.py <out.img> <disp.bin> <k101.bin> <logo0.jpg> <logo1.jpg> <logo2.jpg>

The layout is SigmaStar's: "SSTAR\\0\\0\\0", an entry count, then entries back
to back, each a 32-byte name, its data size, its header size and the
header's remaining fields, then the data. disp.bin's K101_IM2BVL panel gets
k101.bin's parameters and DSI settings and keeps the stock init commands but
for the address mode: U-Boot programs the panel as chutney_drm would and
chutney_drm leaves it alone."""
import struct
import sys

SIZE = 0x20000   # the MXP table's LOGO partition

PARAM, DSI = 148, 76   # MhalPnlParamConfig_t, MhalPnlMipiDsiConfig_t


def k101(entry, new):
    """Each panel is its 32-byte name, its parameters, its DSI settings and
    its commands. The two pointer fields (the name, the command buffer) and
    the command buffer's size stay U-Boot's, since the commands do."""
    entry = bytearray(entry)
    p = entry.index(b'K101_IM2BVL\0') + 32
    d = p + PARAM
    assert len(new) >= PARAM + DSI, len(new)
    assert struct.unpack_from('<I', new, 8)[0] == 11   # MIPI DSI
    keep = entry[p:p + 4], entry[d + 48:d + 56]
    entry[p:d + DSI] = new[:PARAM + DSI]
    entry[p:p + 4], entry[d + 48:d + 56] = keep
    size = struct.unpack_from('<I', entry, d + 52)[0]
    cmds = d + DSI
    assert entry.count(b'\x36\x01', cmds, cmds + size) == 1
    assert new.count(b'\x36\x01', PARAM + DSI) == 1
    entry[entry.index(b'\x36\x01', cmds) + 2] = new[new.index(b'\x36\x01', PARAM + DSI) + 2]
    return bytes(entry)


out, disp, panel, *logos = sys.argv[1:]
assert len(logos) == 3, logos
img = (b'SSTAR\0\0\0' + struct.pack('<I', 1 + len(logos)) +
       k101(open(disp, 'rb').read(), open(panel, 'rb').read()))
for path in logos:
    jpeg = open(path, 'rb').read()
    assert jpeg[:2] == b'\xff\xd8' and jpeg[-2:] == b'\xff\xd9', path
    jpeg += b'\0' * (-len(jpeg) % 4)
    img += b'LOGO'.ljust(32, b'\0') + struct.pack('<III', len(jpeg), 44, 1) + jpeg
assert len(img) <= SIZE, len(img)
open(out, 'wb').write(img + b'\xff' * (SIZE - len(img)))
print(f"{out}: {len(img)} of {SIZE} B")
