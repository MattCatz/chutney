# dmesg.py RAM: print the kernel log (Linux 6.18's printk ringbuffer, 32-bit
# ARM) in a dump of guest RAM from the start of DRAM. A log that has wrapped
# has lost the "Booting Linux" record and is reported as an error.
import struct
import sys

PAGE_OFFSET = 0xC0000000   # VMSPLIT_3G: the dump's offset 0 is this address
RB = struct.Struct("<IIIIII II")   # struct printk_ringbuffer: desc_ring, then text_data_ring's size_bits, data
DESC = struct.Struct("<III")       # struct prb_desc: state_var, text_blk_lpos.begin, .next
INFO = struct.Struct("<QQH")       # struct printk_info: seq, ts_nsec, text_len
INFO_SIZE = 88
COMMITTED, FINALIZED = 1, 2        # enum desc_state, state_var's top two bits
FIRST = b"Booting Linux on physical CPU"


def phys(ram, virt, size):
    off = virt - PAGE_OFFSET
    return off if 0 <= off and off + size <= len(ram) else None


def records(ram, rb):
    count_bits, descs, infos, _, _, _, size_bits, data = RB.unpack_from(ram, rb)
    if not (1 <= count_bits <= 24 and 1 <= size_bits <= 26):
        return
    count, size = 1 << count_bits, 1 << size_bits
    descs = phys(ram, descs, count * DESC.size)
    infos = phys(ram, infos, count * INFO_SIZE)
    data = phys(ram, data, size)
    if descs is None or infos is None or data is None:
        return
    for seq in range(count):
        state_var, begin, nxt = DESC.unpack_from(ram, descs + seq * DESC.size)
        if state_var >> 30 not in (COMMITTED, FINALIZED):
            return
        s, ts, text_len = INFO.unpack_from(ram, infos + seq * INFO_SIZE)
        if s != seq:
            return
        if begin & 1 and nxt & 1:   # data-less: an empty line, or lost
            yield ts, b""
            continue
        if begin >> size_bits == nxt >> size_bits:
            off = begin & (size - 1)
        elif ((begin + size) & 0xFFFFFFFF) >> size_bits == nxt >> size_bits:
            off = 0                   # the block wrapped to the ring's start
        else:
            return
        yield ts, ram[data + off + 4:data + off + 4 + text_len]   # past the block's id


with open(sys.argv[1], "rb") as f:
    ram = f.read()

# The ringbuffer names its data ring by address, its first record's text 4
# bytes in. The string also sits in other memory (the console's line buffer);
# the log is the candidate with the longest walk.
best = []
i = ram.find(FIRST)
while i >= 4:
    needle = struct.pack("<I", PAGE_OFFSET + i - 4)
    j = ram.find(needle)
    while j >= 0:
        rb = j - 28
        if rb >= 0 and rb % 4 == 0:
            walk = list(records(ram, rb))
            if walk and walk[0][1].startswith(FIRST) and len(walk) > len(best):
                best = walk
        j = ram.find(needle, j + 1)
    i = ram.find(FIRST, i + 1)
if not best:
    sys.exit(f"{sys.argv[1]}: no kernel log starting at \"{FIRST.decode()}\"")

for ts, text in best:
    stamp = "[%5d.%06d] " % (ts // 1000000000, ts % 1000000000 // 1000)
    for line in text.decode(errors="replace").split("\n"):
        print(stamp + line)
