{ kernel }:

# ge_nearest.ko, for gfxscaletest. Built in a prepared copy of the kernel
# tree (device/kernel), so its vermagic matches.
kernel.overrideAttrs (o: {
  pname = "ge-nearest";

  postPatch = o.postPatch + ''
    mkdir -p ge_nearest
    cp ${./genearest.c} ge_nearest/ge_nearest.c
    echo 'obj-m := ge_nearest.o' > ge_nearest/Kbuild
    # mhal.ko is a blob: its export for modpost
    printf '0x00000000\tMApi_GFX_SetNearestMode\tmhal\tEXPORT_SYMBOL\n' > ge_nearest/mhal.symvers
  '';

  buildPhase = ''
    runHook preBuild
    mk() {
      make HOSTCFLAGS="-Wall -Wmissing-prototypes -Wstrict-prototypes -O2 -fomit-frame-pointer -std=gnu89 -fcommon" \
           MKIMAGE_BIN="$(command -v mkimage)" COMMITNUMBER=g${builtins.substring 0 8 o.src.rev} BRANCH_ID=takoyaki_dls00v050 \
           BUILDCODEDATE=2022_01_03_11_53_53 BUILDCODEUSER=nix "$@"
    }
    mk modules_prepare
    cp ${kernel}/Module.symvers .   # vmlinux's exports
    mk M=$PWD/ge_nearest KBUILD_EXTRA_SYMBOLS=$PWD/ge_nearest/mhal.symvers modules
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -D -m 644 ge_nearest/ge_nearest.ko $out/ge_nearest.ko
    arm-linux-gnueabihf-strip --strip-unneeded $out/ge_nearest.ko
    runHook postInstall
  '';
})
