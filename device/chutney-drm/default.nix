{ runCommand
, kernel
}:

# The KMS stack's modules (rc.init loads them from the rootfs's /lib/modules
# in loadOrder) and the ioctl header. Built in the kernel tree
# (device/kernel-mainline); carried apart so the rootfs does not take the
# kernel images with it.
let
  loadOrder = [ "drm_panel_orientation_quirks" "drm" "drm_kms_helper" "drm_dma_helper" "chutney_drm" ];
in
runCommand "chutney-drm" { passthru = { inherit loadOrder; inherit (kernel) version; }; } ''
  mkdir -p $out/modules/${kernel.version} $out/include
  for m in ${toString loadOrder}; do
    cp $(find ${kernel}/lib/modules/${kernel.version}/kernel -name $m.ko) $out/modules/${kernel.version}/
  done
  cp ${./chutney_drm.h} $out/include/
''
