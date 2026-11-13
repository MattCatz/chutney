{ stdenv
, cc            # crossPkgs.stdenv.cc, as for the unit's kernel
, unitKernel    # device/kernel: its source and version
, bc
, bison
, flex
, perl
, openssl
, kmod
}:

# The unit's kernel version for QEMU's vexpress-a15, from the same source.
# The card's driver and the filesystems past squashfs are modules, as on the
# unit, so the rootfs's load-fs runs (fs-modules.nix, with armmmci, the PL181's
# driver, in place of mstar-fcie). The PL181 names the card mmcblk0, as on
# the unit; the rootfs goes on a virtio disk.
let
  mk = "make ARCH=arm CROSS_COMPILE=${cc.targetPrefix}";
  dtb = "vexpress-v2p-ca15-tc1";
in
stdenv.mkDerivation {
  pname = "linux-qemu-vexpress";
  inherit (unitKernel) version src;

  nativeBuildInputs = [ cc.cc cc.bintools.bintools bc bison flex perl openssl kmod ];
  hardeningDisable = [ "all" ];
  dontStrip = true;
  enableParallelBuilding = true;

  KBUILD_BUILD_TIMESTAMP = "2026-09-25";
  KBUILD_BUILD_USER = "nix";
  KBUILD_BUILD_HOST = "chutney";

  postPatch = "patchShebangs scripts";

  # The fragment goes onto the defconfig before it is expanded: an expanded
  # .config keeps what a since-disabled option selected. Each fragment option
  # must survive into .config: a dependency it misses is an error here, not
  # a silent n.
  configurePhase = ''
    runHook preConfigure
    scripts/kconfig/merge_config.sh -m arch/arm/configs/vexpress_defconfig ${./kernel.fragment}
    ${mk} olddefconfig
    fail=0
    for line in $(grep '^CONFIG_' ${./kernel.fragment}); do
      grep -qxF "$line" .config || { echo "kernel.fragment: $line did not take" >&2; fail=1; }
    done
    [ $fail = 0 ]
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    ${mk} -j$NIX_BUILD_CORES zImage modules arm/${dtb}.dtb
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out
    cp arch/arm/boot/zImage arch/arm/boot/dts/arm/${dtb}.dtb $out/
    cp .config $out/config
    ${mk} INSTALL_MOD_PATH=$out INSTALL_MOD_STRIP=1 modules_install
    rm -f $out/lib/modules/*/build
    runHook postInstall
  '';
}
