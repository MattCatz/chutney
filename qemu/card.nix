{ runCommand
, closureInfo
, util-linux
, dosfstools
, f2fs-tools
, profile
}:

# QEMU wants SD images sized to a power of two. p2 is made by the same
# f2fs-tools version as the mkfs.f2fs the unit runs.
let
  closure = closureInfo { rootPaths = [ profile ]; };
in
runCommand "chutney-qemu-card" {
  nativeBuildInputs = [ util-linux dosfstools f2fs-tools ];
} ''
  p1start=2048; p1size=65536            # 32 MiB, in 512-byte sectors
  p2start=$((p1start + p1size)); total=524288
  p2size=$((total - p2start))

  truncate -s $((total * 512)) card.img
  printf 'start=%d,size=%d,type=c\nstart=%d,size=%d,type=83\n' \
    $p1start $p1size $p2start $p2size | sfdisk --quiet card.img

  truncate -s $((p1size * 512)) p1.img
  mkfs.vfat -n ONION p1.img > /dev/null

  mkdir -p tree/store
  xargs -a ${closure}/store-paths cp -a -t tree/store
  ln -s ${profile} tree/profile
  truncate -s $((p2size * 512)) p2.img
  mkfs.f2fs -q -f -l nix p2.img
  sload.f2fs -f tree p2.img > /dev/null

  dd if=p1.img of=card.img bs=512 seek=$p1start conv=notrunc status=none
  dd if=p2.img of=card.img bs=512 seek=$p2start conv=notrunc status=none
  mkdir -p $out
  mv card.img $out/
''
