{ stdenv
, fetchFromGitHub
, fetchurl
, autoPatchelfHook
, zlib
, bc
, bison
, flex
, perl
}:

# Vanilla 4.9.84 for QEMU's vexpress-a15. The vendor kernel's fs/f2fs,
# fs/squashfs and fs/overlayfs are unmodified 4.9.84, so this runs the same
# filesystem code as the unit.
let
  toolchain = import ../device/toolchain { inherit stdenv fetchurl autoPatchelfHook zlib; };
  mk = ''make HOSTCFLAGS="-O2 -std=gnu89 -fcommon"'';   # host dtc needs -fcommon under modern GCC
in
stdenv.mkDerivation {
  pname = "linux-qemu-vexpress";
  version = "4.9.84";

  src = fetchFromGitHub {
    owner = "linux-chenxing";
    repo = "linux-chenxing-vendor-slop";
    rev = "19c04ca5b239e6e2277a5b381d1e79482ab9bbc5";   # branch v4.9.84-vanilla
    hash = "sha256-fkWxCDM4Id79xpHKLRN/pPMyuEzTedout8amVAJHTF4=";
  };

  nativeBuildInputs = [ toolchain bc bison flex perl ];
  hardeningDisable = [ "all" ];
  dontStrip = true;
  enableParallelBuilding = true;

  ARCH = "arm";
  CROSS_COMPILE = "arm-linux-gnueabihf-";
  KBUILD_BUILD_TIMESTAMP = "2018-02-22";
  KBUILD_BUILD_USER = "nix";
  KBUILD_BUILD_HOST = "chutney";

  # the rootfs is zstd, as on the unit
  patches = [ ../device/kernel/squashfs-zstd.patch ];

  postPatch = "patchShebangs scripts";

  configurePhase = ''
    runHook preConfigure
    ${mk} vexpress_defconfig
    scripts/kconfig/merge_config.sh -m .config ${./kernel.fragment}
    ${mk} olddefconfig
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    ${mk} -j$NIX_BUILD_CORES zImage dtbs
    runHook postBuild
  '';

  installPhase = ''
    mkdir -p $out
    cp arch/arm/boot/zImage arch/arm/boot/dts/vexpress-v2p-ca15-tc1.dtb $out/
    cp .config $out/config
  '';
}
