{ lib
, stdenv
, fetchFromGitHub
, fetchurl
, autoPatchelfHook
, zlib
, python2
, bc
, bison
, flex
, xz
, perl
, openssl
, ubootTools
, lzop
, which
}:

# Native x86_64 derivation, built with Miyoo's toolchain (device/toolchain).
let
  toolchain = import ../toolchain { inherit stdenv fetchurl autoPatchelfHook zlib; };

  rev = "979122be45d470e959c2245c996fa93dea10069b";
in
stdenv.mkDerivation {
  pname = "linux-miyoo-mini-plus";
  version = "4.9.84-${builtins.substring 0 8 rev}";

  src = fetchFromGitHub {
    owner = "linux-chenxing";
    repo = "linux-chenxing-vendor-slop";
    inherit rev;
    sha256 = "1drjdngbbk93x597s8sz4c8v3585cfv5ryb3srddd5iqx5z3zxh6";
  };

  # With these the 7 modules below match the unit's /config/modules section for
  # section, except ehci-hcd.ko (ehci-monitor-work). sdmmc and crypto are
  # TAKOYAKI_DLC00V030's (100ask sigmstar-202d/kernel d2c65082): this tree's
  # sdmmc fails probe without a `slot-pwr-on-delay` the stock DTS does not have.
  patches = [
    ./sstar-sdmmc-crypto-dlc00v030.patch
    ./ehci-iso-stream-last-frame.patch
    ./ehci-monitor-work.patch
    ./gpio-keys-polled-input.patch
    ./squashfs-zstd.patch
  ];

  nativeBuildInputs = [ toolchain python2 bc bison flex xz perl openssl ubootTools lzop which ];

  hardeningDisable = [ "all" ];
  dontStrip = true;
  dontPatchELF = true;
  enableParallelBuilding = true;

  ARCH = "arm";
  CROSS_COMPILE = "arm-linux-gnueabihf-";
  KBUILD_BUILD_TIMESTAMP = "2022-01-03T11:53:53+09:00";   # the source commit's date
  KBUILD_BUILD_USER = "nix";
  KBUILD_BUILD_HOST = "chutney";

  postPatch = ''
    cp ${./infinity2m-miyoo-mini-plus.dts} arch/arm/boot/dts/infinity2m-miyoo-mini-plus.dts
    cp ${./axp223-poweroff.c} drivers/misc/axp223-poweroff.c
    echo 'obj-y += axp223-poweroff.o' >> drivers/misc/Makefile
    mkdir -p drivers/gpu/drm/chutney
    for f in chutney_drm.c chutney_drm.h panel_k101.h Kconfig Makefile; do
      cp ${../chutney-drm}/$f drivers/gpu/drm/chutney/$f
    done
    # Kconfig only: the driver is built after the tree, as an external module
    echo 'source "drivers/gpu/drm/chutney/Kconfig"' >> drivers/gpu/drm/Kconfig
    mkdir -p sound/chutney
    for f in chutney_snd.c Kconfig Makefile; do
      cp ${../chutney-snd}/$f sound/chutney/$f
    done
    echo 'source "sound/chutney/Kconfig"' >> sound/Kconfig
    patchShebangs scripts ms_pack_modules.sh   # the `modules` target runs the latter
  '';

  # The vendor `makefile` wrapper runs each target as its own sub-make; never
  # pass two targets to one make. A fetched source has no git, so the image
  # name's commit, branch, date and user are given on the command line. Host
  # dtc needs -fcommon under modern GCC. The tree has no scripts/mkimage; the
  # uImage recipe's `-C mz` step fails with upstream mkimage and is harmless.
  configurePhase = ''
    runHook preConfigure
    mk() {
      make HOSTCFLAGS="-Wall -Wmissing-prototypes -Wstrict-prototypes -O2 -fomit-frame-pointer -std=gnu89 -fcommon" \
           MKIMAGE_BIN="$(command -v mkimage)" COMMITNUMBER=g${builtins.substring 0 8 rev} BRANCH_ID=takoyaki_dls00v050 \
           BUILDCODEDATE=2022_01_03_11_53_53 BUILDCODEUSER=nix "$@"
    }
    mk infinity2m_ssc011a_s01a_defconfig
    scripts/kconfig/merge_config.sh -m .config ${./miyoo-mini-plus.fragment}
    mk olddefconfig
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    mk() {
      make HOSTCFLAGS="-Wall -Wmissing-prototypes -Wstrict-prototypes -O2 -fomit-frame-pointer -std=gnu89 -fcommon" \
           MKIMAGE_BIN="$(command -v mkimage)" COMMITNUMBER=g${builtins.substring 0 8 rev} BRANCH_ID=takoyaki_dls00v050 \
           BUILDCODEDATE=2022_01_03_11_53_53 BUILDCODEUSER=nix "$@"
    }
    mk -j$NIX_BUILD_CORES Image
    mk -j$NIX_BUILD_CORES zImage
    mk -j$NIX_BUILD_CORES modules
    # chutney_drm calls into Miyoo's mhal.ko and mi_sys.ko, which this tree
    # does not build; their exports go to this modpost pass alone (in the
    # tree's own, they would turn it external and drop vmlinux's exports from
    # Module.symvers).
    mk -j$NIX_BUILD_CORES M=drivers/gpu/drm/chutney KBUILD_EXTRA_SYMBOLS=${../chutney-drm/blobs.symvers} modules
    mk -j$NIX_BUILD_CORES M=sound/chutney KBUILD_EXTRA_SYMBOLS=${../chutney-snd/blobs.symvers} modules
    # uImage.xz is flashed into the KERNEL partition (mtd1), 2 MiB (0x200000)
    # including the 64-byte uImage header. Every built-in option counts
    # against that, so drivers the unit can load later are better as modules.
    test -s arch/arm/boot/uImage.xz
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out
    cp arch/arm/boot/uImage.xz arch/arm/boot/Image System.map Module.symvers $out/
    cp .config $out/config
    cp arch/arm/boot/dts/infinity2m-miyoo-mini-plus.dtb $out/
    # The GPL modules the unit loads from /config/modules, stripped the way
    # SigmaStar's image build strips them.
    # kdrv_sdmmc, mmc_core, mmc_block, fat and vfat are built in.
    for m in drivers/sstar/crypto/mdrv_crypto \
             drivers/usb/host/ehci-hcd drivers/usb/storage/usb-storage drivers/scsi/sd_mod \
             fs/fat/msdos fs/ntfs/ntfs fs/nls/nls_utf8; do
      install -D -m 644 $m.ko $out/modules/4.9.84/$(basename $m).ko
      arm-linux-gnueabihf-strip --strip-unneeded $out/modules/4.9.84/$(basename $m).ko
    done
    # KMS (device/chutney-drm): DRM core and helpers, then the driver.
    for m in drivers/i2c/algos/i2c-algo-bit drivers/gpu/drm/drm drivers/gpu/drm/drm_kms_helper \
             drivers/gpu/drm/chutney/chutney_drm; do
      install -m 644 $m.ko $out/modules/4.9.84/$(basename $m).ko
      arm-linux-gnueabihf-strip --strip-unneeded $out/modules/4.9.84/$(basename $m).ko
    done
    install -D -m 644 drivers/gpu/drm/chutney/chutney_drm.h $out/include/chutney_drm.h
    # the line out (device/chutney-snd)
    install -m 644 sound/chutney/chutney_snd.ko $out/modules/4.9.84/chutney_snd.ko
    arm-linux-gnueabihf-strip --strip-unneeded $out/modules/4.9.84/chutney_snd.ko
    runHook postInstall
  '';

  meta = with lib; {
    description = "Miyoo Mini Plus stock-ABI kernel 4.9.84 with USER_NS and f2fs, and its GPL in-tree modules";
    platforms = [ "x86_64-linux" ];
  };
}
