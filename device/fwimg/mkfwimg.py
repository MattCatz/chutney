#!/usr/bin/env python3
"""Build a miyoo354_fw.img: U-Boot script header (16 KiB, 0xFF padded), then
each payload at a 4 KiB boundary.
usage: mkfwimg.py <build-version> <id> <out.img> KERNEL=<uImage.xz> [rootfs=<squashfs>] [miservice=<squashfs>] [LOGO=<logo.img>]"""
import sys
ver, fwid, out = sys.argv[1:4]
parts = dict(a.split('=', 1) for a in sys.argv[4:])
HDR = 0x4000
SIZE = {'KERNEL': 0x200000, 'rootfs': 0x1c0000, 'miservice': 0x370000, 'LOGO': 0x20000}   # the MXP table's partitions
assert 'KERNEL' in parts and set(parts) <= set(SIZE), parts

# U-Boot's number parser only takes lowercase 0x: {:#x}, never {:#X}.
script = f"build:{ver}\n"
payload = b''
for name in ('KERNEL', 'rootfs', 'miservice', 'LOGO'):
    if name not in parts:
        continue
    data = open(parts[name], 'rb').read()
    assert len(data) <= SIZE[name], (name, len(data))
    off = HDR + len(payload)
    script += f"""
# File Partition: {name.lower()}
mxp r.info {name}
sf probe 0
sf erase ${{sf_part_start}} ${{sf_part_size}}
fatload mmc 0 0x21000000 $(SdUpgradeImage) {len(data):#x} {off:#x}
sf write 0x21000000 ${{sf_part_start}} {len(data):#x}
"""
    if name == 'KERNEL':
        script += f"""setenv sf_kernel_start ${{sf_part_start}}
setenv sf_kernel_size ${{sf_part_size}}
setenv miyoo_version {ver}
"""
    payload += data + b'\xff' * (-len(data) % 0x1000)
# Stock's bootargs with a 1 MiB MMA heap: mi_sys's own allocations are all
# that is left in it (128 KiB CMDMEM and 4 KiB of log config).
script += f"""
# File Partition: set_config
setenv bootargs console=ttyS0,115200 root=/dev/mtdblock4 rootfstype=squashfs ro init=/linuxrc LX_MEM=0x7f00000 mma_heap=mma_heap_name0,miu=0,sz=0x100000 mma_memblock_remove=1 highres=off mmap_reserved=fb,miu=0,sz=0x300000,max_start_off=0x7C00000,max_end_off=0x7F00000 chutney.fw={fwid}
saveenv
reset
% <- this is end of script symbol
"""
script = script.encode()
assert len(script) < HDR
open(out, 'wb').write(script + b'\xff' * (HDR - len(script)) + payload)
print(f"{out}: script {len(script)} B, {', '.join(parts)}, total {HDR + len(payload)} B, build:{ver}")
