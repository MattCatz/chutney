# sequence_sizes.h from the ROM's own sequence table, in place of the MIPS
# objects the decomp measures: the handheld build reads only Sequence_0_SIZE.
import struct
import sys

sys.path.insert(0, "tools")
import version_config

version, out = sys.argv[1:]
config = version_config.load_version_config(version)
code = open(f"extracted/{version}/baserom/code", "rb").read()
table = config.variables["gSequenceTable"] - config.dmadata_segments["code"].vram
# a 16-byte header, then 16-byte entries of rom offset, size, ...
size = struct.unpack(">I", code[table + 0x14 : table + 0x18])[0]
with open(out, "w") as f:
    f.write(f"#ifndef SEQUENCE_SIZES\n#define SEQUENCE_SIZES\n\n#define Sequence_0_SIZE 0x{size:X}\n\n#endif\n")
