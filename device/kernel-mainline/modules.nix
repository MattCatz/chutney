{ runCommand
, fetchurl
, squashfsTools
, kernel
}:

# The miservice partition (mtd5, mounted at /config): this kernel's modules
# and their firmware. The upgrade image flashes it with the kernel, so a module
# never meets a kernel of another build.
# kernel's module tree and the firmware its modules load, for what the
# store's services load (USB, Wi-Fi, sound, what the kernel asks for on
# demand). The upgrade image flashes it with the kernel, so a module never
# meets a kernel of another build. The display's and the card's modules are
# the rootfs's own (device/chutney-drm, fs-modules.nix).
let
  rtl8188fu = fetchurl {
    name = "rtl8188fufw.bin";
    url = "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/rtlwifi/rtl8188fufw.bin?h=20251011";
    sha256 = "07rfyqwi4qcy6byk6vw6k9264qmn7p22jii8sh73zf1jf1nrs676";
  };
in
runCommand "miservice" { nativeBuildInputs = [ squashfsTools ]; } ''
  R=$TMPDIR/root
  mkdir -p $R/lib/firmware/rtlwifi
  cp -r --no-preserve=mode ${kernel}/lib/modules $R/lib/
  cp ${rtl8188fu} $R/lib/firmware/rtlwifi/rtl8188fufw.bin
  mkdir -p $out
  mksquashfs $R $out/miservice.squashfs -comp zstd -Xcompression-level 19 -b 131072 -all-root -noappend -quiet
  size=$(stat -c %s $out/miservice.squashfs)
  echo "miservice.squashfs: $size bytes of $((0x370000))"
  [ "$size" -le $((0x370000)) ]
''
