#!/usr/bin/env python3
"""usage: export.py <in.ko> <out.ko> <symbol>...

Adds EXPORT_SYMBOLs to a 4.9 ARM module (Miyoo's mhal.ko) for global
functions it defines but does not export. __ksymtab is an array of
{ value, name } words, each with an R_ARM_ABS32 in .rel__ksymtab: value
against the function, name against __ksymtab_strings with the string's
offset as the implicit addend. The loader bsearches it by name, so new
entries go in sorted position. The three rebuilt sections are appended to
the file and their headers repointed; the old bytes stay, unused.
"""
import struct
import sys

R_ARM_ABS32 = 2


def main(src, dst, names):
    d = bytearray(open(src, 'rb').read())
    assert d[:4] == b'\x7fELF' and d[4] == 1 and d[5] == 1, 'not ELF32 LE'
    assert struct.unpack_from('<H', d, 0x10)[0] == 1, 'not relocatable'
    shoff = struct.unpack_from('<I', d, 0x20)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x2e)
    hdr = lambda i: list(struct.unpack_from('<10I', d, shoff + i * shentsize))
    secs = [hdr(i) for i in range(shnum)]
    cstr = lambda b, o: bytes(b[o:b.index(b'\0', o)])
    secname = lambda s: cstr(d, secs[shstrndx][4] + s[0]).decode()
    byname = {secname(s): i for i, s in enumerate(secs)}
    assert '__kcrctab' not in byname, 'CRCs (MODVERSIONS) not handled'
    K, S = byname['__ksymtab'], byname['__ksymtab_strings']
    R = byname['.rel__ksymtab']
    assert secs[R][1] == 9 and secs[R][7] == K
    sec = lambda i: bytes(d[secs[i][4]:secs[i][4] + secs[i][5]])
    ksym, rel, strs = sec(K), sec(R), bytearray(sec(S))

    symtab = secs[secs[R][6]]
    symstr = secs[symtab[6]]
    def sym(i):
        nm, val, size, info, other, shndx = struct.unpack_from('<IIIBBH', d, symtab[4] + i * 16)
        return cstr(d, symstr[4] + nm), info, shndx
    nsyms = symtab[5] // 16

    # each entry: (name, value reloc's symbol index, name reloc's symbol index)
    relocs = {}
    for i in range(len(rel) // 8):
        off, info = struct.unpack_from('<II', rel, i * 8)
        assert info & 0xff == R_ARM_ABS32, hex(info)
        relocs[off] = info >> 8
    n = len(ksym) // 8
    assert len(relocs) == 2 * n
    entries = []
    for i in range(n):
        value, name = struct.unpack_from('<II', ksym, i * 8)
        assert value == 0 and sym(relocs[8 * i + 4])[2] == S
        entries.append((cstr(strs, name), relocs[8 * i], relocs[8 * i + 4], name))
    assert [e[0] for e in entries] == sorted(e[0] for e in entries), '__ksymtab not sorted'
    strsym = entries[0][2]

    for name in (x.encode() for x in names):
        assert name not in (e[0] for e in entries), f'{name} already exported'
        idx = [i for i in range(nsyms) if sym(i)[0] == name]
        assert len(idx) == 1, f'{name}: {len(idx)} symbols'
        _, info, shndx = sym(idx[0])
        assert info >> 4 == 1 and info & 0xf == 2 and shndx != 0, f'{name}: not a defined global function'
        entries.append((name, idx[0], strsym, len(strs)))
        strs += name + b'\0'
    entries.sort(key=lambda e: e[0])

    ksym = b''.join(struct.pack('<II', 0, e[3]) for e in entries)
    rel = b''.join(struct.pack('<II', 8 * i, e[1] << 8 | R_ARM_ABS32) +
                   struct.pack('<II', 8 * i + 4, e[2] << 8 | R_ARM_ABS32)
                   for i, e in enumerate(entries))
    for i, data in ((K, ksym), (R, rel), (S, bytes(strs))):
        d += b'\0' * (-len(d) % 4)
        secs[i][4], secs[i][5] = len(d), len(data)
        d += data
    for i, s in enumerate(secs):
        struct.pack_into('<10I', d, shoff + i * shentsize, *s)
    open(dst, 'wb').write(d)
    print(f'{src}: {n} -> {len(entries)} exports: {" ".join(names)}')


if __name__ == '__main__':
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3:])
