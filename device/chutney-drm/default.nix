{ runCommand
, kernel
, mhal     # device/mhal: Miyoo's, with the exports chutney adds
}:

# The KMS stack's modules, in load order (load-modules) after mhal.ko, and
# the ioctl header. Built in the kernel tree (device/kernel); carried apart so the
# store does not take the kernel images with them.
runCommand "chutney-drm" { } ''
  mkdir -p $out/modules/4.9.84 $out/include
  for m in i2c-algo-bit drm drm_kms_helper chutney_drm; do
    cp ${kernel}/modules/4.9.84/$m.ko $out/modules/4.9.84/
  done
  cp ${mhal}/modules/4.9.84/mhal.ko $out/modules/4.9.84/
  cp ${kernel}/include/chutney_drm.h $out/include/
''
