{ runCommand
, kernel
}:

# Built in the kernel tree (device/kernel-mainline); carried apart so the
# rootfs does not take the kernel images with it.
let
  loadOrder = [ "drm_panel_orientation_quirks" "drm" "drm_kms_helper" "drm_dma_helper" "chutney_drm" ];
in
runCommand "chutney-drm" { passthru = { inherit loadOrder; inherit (kernel) version; }; } ''
  mkdir -p $out/include
  cd ${kernel}/lib/modules/${kernel.version}
  for m in ${toString loadOrder}; do
    f=$(find kernel -name $m.ko)
    [ -n "$f" ]
    echo $f >> $out/load-paths
  done
  cp ${./chutney_drm.h} $out/include/
''
