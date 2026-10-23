{ runCommand
, squashfsTools
, kernel   # device/kernel: its GPL modules
}:

# The miservice partition (mtd5, mounted at /config): what is left of stock's
# once nothing unused stays, the rest as Miyoo shipped it (md5s match the
# unit's, ../onion-peel/stock/modules/md5-device.txt).
#   modules/4.9.84/mi_*.ko   SigmaStar's MI drivers, which load-modules loads
#   vdec_fw/*/chagall.bin    mi_vdec's decoder firmware, by absolute path
#   config_tool, mmap.ini    mi_sys runs /config/config_tool load_mmap on
#                            /config/mmap.ini as it loads. It needs
#                            /lib/ld-linux-armhf.so.3, which the rootfs does
#                            not have, so the exec fails and mi_gfx and
#                            mi_venc fall back to allocating from MMA.
#   riu_r                    mi_sys's and mi_vdec's error dumps run it
# The GPL modules are this kernel's, ehci-hcd with its ehci-monitor-work
# patch; the others match stock's code (ntfs differs only by USER_NS).
# Dropped from stock: the display stack chutney_drm replaced (mhal.ko, whose
# patched copy the rootfs carries, mi_disp, mi_panel, fbdev.ko, fbdev.ini,
# LCM/), modules the kernel builds in (fat, vfat, mmc_core, mmc_block,
# kdrv_sdmmc), the SSW101B Wi-Fi stack (wifi/, a chip the MM+ does not have),
# lib/, terminfo/, miu_protect, riu_w, dump_config and dump_mmap.
runCommand "miservice" { nativeBuildInputs = [ squashfsTools ]; } ''
  R=$TMPDIR/root
  M=$R/modules/4.9.84
  install -d $M $R/vdec_fw/latency $R/vdec_fw/normal
  install -m 644 -t $M ${./modules/4.9.84}/*.ko
  for m in ehci-hcd usb-storage sd_mod mdrv_crypto msdos ntfs nls_utf8; do
    install -m 644 ${kernel}/modules/4.9.84/$m.ko $M/
  done
  install -m 644 ${./vdec_fw/latency/chagall.bin} $R/vdec_fw/latency/chagall.bin
  install -m 644 ${./vdec_fw/normal/chagall.bin} $R/vdec_fw/normal/chagall.bin
  install -m 755 ${./config_tool} $R/config_tool
  install -m 755 ${../../onion/miyoo-blobs/riu_r} $R/riu_r
  install -m 644 ${./mmap.ini} $R/mmap.ini
  mkdir -p $out
  mksquashfs $R $out/miservice.squashfs -comp zstd -Xcompression-level 19 -b 131072 -all-root -noappend -quiet
''
