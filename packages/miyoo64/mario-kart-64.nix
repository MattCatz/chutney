{ lib, stdenv, buildPackages, requireFile, pkg-config
, src
, torch
, SDL
, padsp        # Miyoo's OSS shim (packages/padsp)
, debugInfo ? false   # -g and unstripped, for perf record --call-graph dwarf
}:

# The build needs the ROM, but its data is linked NOLOAD and recipes.bin
# records how to rebuild it from the player's ROM on first start.
let
  rom = requireFile {
    name = "mk64-us.z64";
    sha1 = "579c48e211ae952530ffc8738709f078d5dd215e";   # miyoo64's mario-kart-64/miyoo/game.json
    message = ''
      Mario Kart 64 (USA), 12582912 bytes. Add your own dump to the store:
        cp <rom>.z64 mk64-us.z64 && nix-store --add-fixed sha1 mk64-us.z64
    '';
  };
  python = buildPackages.python3.withPackages (ps: [ ps.pillow ]);
  makeFlags = [
    "-f" "Makefile.handheld" "PLAT=miyoo"
    "MIYOO_CROSS=${stdenv.cc.targetPrefix}"
    # libpadsp first in DT_NEEDED: its open() of /dev/dsp must win over libc's
    "SDL_LIBS=-L${padsp}/lib -lpadsp -lSDL"
    "COLOR=0"
  ] ++ lib.optional debugInfo "EXTRA_CFLAGS=-g";
in
stdenv.mkDerivation {
  pname = "miyoo64-mario-kart-64${lib.optionalString debugInfo "-dbg"}";
  dontStrip = debugInfo;
  version = "b2ec3cb";
  inherit src;
  sourceRoot = "${src.name}/mario-kart-64/base-psp";
  patches = [ ./mk64-native-present.patch ];

  depsBuildBuild = [ buildPackages.stdenv.cc ];
  nativeBuildInputs = [ pkg-config python torch ];
  buildInputs = [ SDL padsp ];

  # the decomp's layout tricks (-no-pie, -Ttext-segment, toplevel order) and
  # bit-exact asset objects want the compiler's flags as the Makefile gives them
  hardeningDisable = [ "all" ];
  # written for GCC 8.3; GCC 14 made these errors
  env.NIX_CFLAGS_COMPILE = "-Wno-error=implicit-function-declaration -Wno-error=implicit-int -Wno-error=return-mismatch";
  dontConfigure = true;
  enableParallelBuilding = true;

  postPatch = ''
    patchShebangs tools
  '';

  buildPhase = ''
    runHook preBuild
    sdlflags="$($PKG_CONFIG --cflags sdl) -D_GNU_SOURCE=1 -D_REENTRANT -D_FILE_OFFSET_BITS=64"
    cp ${rom} baserom.us.z64
    chmod 644 baserom.us.z64

    make -C tools CC=$CC_FOR_BUILD mio0 n64graphics displaylist_packer n64cksum tkmk00 extract_data_for_mio
    python3 extract_assets.py us
    torch code baserom.us.z64
    torch header baserom.us.z64

    # The shipped recipes describe the union toolchain's (GCC 8.3) asset
    # layout; derive this compiler's from the ROM, then link recipes.bin.
    make -j$NIX_BUILD_CORES ${lib.escapeShellArgs makeFlags} "SDL_CFLAGS=$sdlflags" build/miyoo/mk64 build/miyoo/assets.bin
    make ${lib.escapeShellArgs makeFlags} "SDL_CFLAGS=$sdlflags" assets-recipes
    make ${lib.escapeShellArgs makeFlags} "SDL_CFLAGS=$sdlflags" all
    [ "$(head -c 8 build/miyoo/recipes.bin)" = MK64RCP1 ]
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    # recipes.bin is found next to /proc/self/exe
    install -D -m 755 build/miyoo/mk64 $out/libexec/miyoo64/mk64
    install -D -m 644 build/miyoo/recipes.bin $out/libexec/miyoo64/recipes.bin

    mkdir -p $out/share/chutney/launch/App/MarioKart64
    substitute ${./launch.sh} $out/share/chutney/launch/App/MarioKart64/launch.sh \
      --subst-var-by exe $out/libexec/miyoo64/mk64
    chmod 755 $out/share/chutney/launch/App/MarioKart64/launch.sh

    # the card folder MainUI lists (config.json, icon); its launch.sh is the
    # shim chutney-sync.sh writes
    A=$out/share/chutney/apps/App/MarioKart64
    install -D -m 644 ../miyoo/icon_release.png $A/icon.png
    sed -e 's/@TITLE@/Mario Kart 64/' -e 's/@ROMNAME@/Mario Kart 64 (USA)/' ../miyoo/templates/app_config.json > $A/config.json
    runHook postInstall
  '';

  # assets.bin is the ROM's data: it must never reach $out
  postInstall = ''
    if find $out -name 'assets.bin' -o -name '*.z64' | grep .; then echo "ROM data in \$out"; exit 1; fi
  '';
}
