#!/usr/bin/env nix-shell
#!nix-shell -i bash -p dosfstools mtools gcc python3
# Exercise device/bootstrap/carve.c against a FAT32 image, no root needed.
#   tools/carve-test.sh [workdir]
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-$(mktemp -d)}
mkdir -p "$work"; cd "$work"
echo "workdir $work"
fail() { echo "FAIL: $*"; exit 1; }
ok() { echo "ok: $*"; }

gcc -O2 -Wall -o carve "$here/device/bootstrap/carve.c" || fail "compile"

IMG=card.img; OFF="$IMG@@4194304"   # partition 1 starts at sector 8192
SECTORS=$((4 * 1024 * 1024 * 1024 / 512))
mkimg() {
  rm -f "$IMG"; truncate -s 4G "$IMG"
  python3 - "$IMG" $SECTORS <<'EOF'
import struct, sys
img, total = sys.argv[1], int(sys.argv[2]); start = 8192
m = bytearray(512)
m[446:462] = bytes([0x00, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF]) + struct.pack('<II', start, total - start)
m[510:512] = b'\x55\xAA'
with open(img, 'r+b') as f: f.write(m)
EOF
  mkfs.fat -F 32 -s 64 -S 512 --offset 8192 "$IMG" $(( (SECTORS - 8192) / 2 )) > /dev/null || fail "mkfs.fat"
}
m() { mtools_skip_check=1 "$@"; }
parts() { python3 - "$IMG" <<'EOF'
import struct, sys
m = open(sys.argv[1], 'rb').read(512)
for i in range(4):
    e = m[446+16*i:462+16*i]
    if e[4]:
        s, l = struct.unpack('<II', e[8:16]); print(f"part{i+1} type {e[4]:#x} start {s} len {l} end {s+l}")
f = open(sys.argv[1], 'rb'); f.seek(8192*512); b = f.read(512)
tot = struct.unpack_from('<I', b, 32)[0]; rsv = struct.unpack_from('<H', b, 14)[0]; fatsz = struct.unpack_from('<I', b, 36)[0]
print("fat32 totsec", tot, "whole clusters", (tot - rsv - 2*fatsz) % 64 == 0)
EOF
}

echo "== fresh image"
mkimg
m mmd -i "$OFF" ::/Roms ::/Saves ::/.tmp_update || fail "mmd"
echo hello > hello.txt; m mcopy -i "$OFF" hello.txt ::/Roms/ || fail "mcopy"
./carve check $IMG > check1.txt; rc=$?; cat check1.txt
[ $rc -eq 0 ] || fail "check on a fresh image returned $rc"
./carve apply $IMG > apply1.txt || fail "apply on a fresh image"
grep -q '^reboot$' apply1.txt || fail "apply did not say reboot"
./carve check $IMG > /dev/null 2> check1b.err; [ $? -eq 2 ] && grep -q 'more than one partition' check1b.err || fail "second check should refuse"
ok "refuses an already carved card"
parts | tee parts1.txt
grep -q '^part2 type 0x83 .* end '"$SECTORS"'$' parts1.txt || fail "partition 2 does not end at the device end"
grep -q 'whole clusters True' parts1.txt || fail "cut is not whole clusters"
p1len=$(awk '/^part1/ {print $7}' parts1.txt)
dd if=$IMG of=p1.img bs=512 skip=8192 count=$p1len status=none
fsck.fat -n p1.img > fsck1.txt 2>&1; rc=$?; tail -2 fsck1.txt
[ $rc -eq 0 ] || fail "fsck.fat returned $rc"
m mdir -i "$OFF" ::/Roms > mdir1.txt || fail "mdir after shrink"
grep -q hello mdir1.txt || fail "hello.txt missing after shrink"
m mtype -i "$OFF" ::/Roms/hello.txt > mtype1.txt || fail "mtype"
grep -q hello mtype1.txt || fail "content changed"
ok "shrunk filesystem: fsck clean, file intact"

echo "== used image: tail owners"
mkimg
# cut at 3 GiB: fill ~3.1 GiB so the allocator passes the cut, then make a
# directory and a small file that land in the tail.
dd if=/dev/zero of=big.bin bs=1M count=3100 status=none
m mcopy -i "$OFF" big.bin ::/big.bin || fail "mcopy big"
m mmd -i "$OFF" ::/TailDir ::/TailDir/sub || fail "mmd tail"
echo tail > tail.txt
m mcopy -i "$OFF" tail.txt ::/TailDir/sub/tail.txt || fail "mcopy tail"
m mcopy -i "$OFF" tail.txt ::/tail-root.txt || fail "mcopy tail-root"
./carve check $IMG > check2.txt; rc=$?; cat check2.txt
[ $rc -eq 1 ] || fail "check on a used tail returned $rc, expected 1"
./carve owners $IMG > owners2.txt || fail "owners"; cat owners2.txt
grep -q '^F [0-9]* /big.bin$' owners2.txt || fail "big file not reported"
grep -q '^D [0-9]* /TailDir$' owners2.txt || fail "directory not reported"
grep -q '^F [0-9]* /TailDir/sub/tail.txt$' owners2.txt || fail "nested file not reported"
grep -q '^F [0-9]* /tail-root.txt$' owners2.txt || fail "root-level tail file not reported"
./carve apply $IMG > /dev/null 2> apply2.err && fail "apply succeeded on a dirty tail"
grep -q 'tail not empty' apply2.err || fail "apply refused for the wrong reason: $(cat apply2.err)"
ok "owners reported, apply refused"
# free the tail as the bootstrap would (deletion here, since nothing is mounted)
m mdel -i "$OFF" ::/big.bin ::/tail-root.txt ::/TailDir/sub/tail.txt || fail "mdel"
m mrd -i "$OFF" ::/TailDir/sub ::/TailDir || fail "mrd"
./carve check $IMG > check3.txt || fail "tail not clean after cleanup: $(cat check3.txt)"
./carve apply $IMG > apply3.txt || fail "apply after cleanup"
grep -q '^reboot$' apply3.txt || fail "apply did not say reboot"
ok "apply after cleanup"
echo "all good"
