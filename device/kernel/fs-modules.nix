{ runCommand
, kernel
, sdHost ? "mstar-fcie" # the SD host's driver; QEMU's vexpress has armmmci
}:

# Modules in the rootfs, loaded in loadOrder by its load-fs service. The SD
# host is one so that nothing of the card runs before the display is up; built
# in, they would not fit the KERNEL partition.
let
  loadOrder = [ "mmc_core" "mmc_block" sdHost "nls_base" "nls_cp437" "nls_iso8859-1" "nls_utf8" "fat" "vfat" "f2fs" "overlay"
                "zlib_inflate" "zlib_deflate" "jffs2" ];
in
runCommand "chutney-fs-modules" { passthru = { inherit loadOrder; inherit (kernel) version; }; } ''
  mkdir -p $out/modules/${kernel.version}
  for m in ${toString loadOrder}; do
    cp $(find ${kernel}/lib/modules/${kernel.version}/kernel -name $m.ko) $out/modules/${kernel.version}/
  done
''
