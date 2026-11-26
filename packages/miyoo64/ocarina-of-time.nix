{ lib, stdenv, buildPackages, fetchFromGitHub, requireFile, pkg-config
, SDL, zlib
, ubsan ? false   # -fsanitize=undefined on the game and port code; reports go to data/console.log
}:

# The build needs the ROM, but its data is linked NOLOAD and oot_recipes.bin
# records how to rebuild it from the player's ROM on first start.
let
  src = fetchFromGitHub {
    owner = "mr-finster";
    repo = "miyoo64";
    rev = "e00bece892b594afa5a6fa50bcffc2c92ac11c01";
    sparseCheckout = [ "ocarina-of-time" ];
    hash = "sha256-4+2p9elARqs4AWdLh7i6M5p59e/AQFYC59mJAggYyXc=";
  };
  rom = requireFile {
    name = "oot-us-1.0.z64";
    sha1 = "ad69c91157f6705e8ab06c79fe08aad47bb57ba7";   # miyoo64's ocarina-of-time/miyoo/game.json
    message = ''
      The Legend of Zelda: Ocarina of Time (USA) 1.0, 33554432 bytes, .z64
      byte order. Add your own dump to the store:
        cp <rom>.z64 oot-us-1.0.z64 && nix-store --add-fixed sha1 oot-us-1.0.z64
    '';
  };
  py = buildPackages.callPackage ./oot-python.nix { };
  python = buildPackages.python3.withPackages (ps: with ps; [
    pyyaml pyelftools rich colorama pillow py.crunch64 py.ipl3checksum py.pygfxd
  ]);
  tc = stdenv.cc.targetPrefix;
  makeFlags = [
    "-f" "Makefile.handheld" "PLAT=miyoo" "PYTHON=python3"
    "CC=${tc}gcc" "ARM_CC=${tc}gcc" "OBJCOPY=${tc}objcopy" "OBJDUMP=${tc}objdump"
    "NM=${tc}nm" "READELF=${tc}readelf"
  ] ++ lib.optional ubsan "EXTRA_CFLAGS=-fsanitize=undefined";
in
stdenv.mkDerivation {
  pname = "miyoo64-ocarina-of-time${lib.optionalString ubsan "-ubsan"}";
  version = "e00bece";
  inherit src;
  sourceRoot = "${src.name}/ocarina-of-time/port";

  depsBuildBuild = [ buildPackages.stdenv.cc buildPackages.zlib buildPackages.libxml2.dev ];
  nativeBuildInputs = [ pkg-config python buildPackages.which ]
    ++ lib.optional ubsan buildPackages.removeReferencesTo;
  buildInputs = [ SDL zlib ];

  # the decomp's layout tricks (-no-pie, -Ttext-segment) and the asset objects
  # want the compiler's flags as the Makefile gives them
  hardeningDisable = [ "all" ];
  # written for GCC 8.3; GCC 14 made these errors
  env = {
    NIX_CFLAGS_COMPILE = "-Wno-error=incompatible-pointer-types";
  } // lib.optionalAttrs ubsan { NIX_CFLAGS_LINK = "-fsanitize=undefined -static-libubsan"; };
  dontConfigure = true;
  enableParallelBuilding = true;

  patches = [
    # no MIPS toolchain: nothing built here is for the N64
    ./oot-no-mips.patch
    # the asset pack takes each symbol's offset from the extractor, not from
    # how GCC aligned it
    ./oot-asset-offsets.patch
  ];

  # oot-gfx/ and oot-kit/ replace upstream's renderer and worker files whole
  postPatch = ''
    patchShebangs tools
    cp ${./oot-gfx}/* src/port/hh/gfx/
    cp ${./oot-kit}/* kit/platform/
    chmod u+w src/port/hh/gfx/* kit/platform/*
  '';

  buildPhase = ''
    runHook preBuild
    cp ${rom} baseroms/ntsc-1.0/baserom.z64
    chmod 644 baseroms/ntsc-1.0/baserom.z64

    # host tools; fado, com-plugin and IDO only serve the N64 link
    make -C tools CC=gcc -j$NIX_BUILD_CORES bin2c elf2rom makeromfs mkdmadata mkldscript preprocess_pragmas reloc_prereq vtxdis
    make -C tools/audio CC=gcc -j$NIX_BUILD_CORES
    make -C tools/assets CC=gcc -j$NIX_BUILD_CORES

    # make setup, less its venv and tools steps
    V=ntsc-1.0 X=extracted/ntsc-1.0
    python3 tools/decompress_baserom.py $V
    python3 tools/extract_baserom.py baseroms/$V/baserom-decompressed.z64 $X/baserom -v $V
    python3 -m tools.assets.extract $X/baserom $X -v $V -j$NIX_BUILD_CORES
    python3 tools/extract_incbins.py $X/baserom $X/incbin -v $V
    python3 tools/extract_text.py $X/baserom $X/text -v $V
    python3 tools/extract_audio.py -b $X/baserom -o $X -v $V --read-xml
    [ -n "$(find $X/assets -name '*.offsets' | head -1)" ]

    # the N64 build's generated files that the handheld build includes
    B=build/$V
    make -j$NIX_BUILD_CORES SHELL=$(command -v bash) CC_CHECK=true VERSION=$V REGION=US PYTHON=python3 asset_files \
      $B/assets/text/message_data.enc.nes.h $B/assets/text/message_data.enc.jpn.h \
      $B/assets/text/message_data_staff.enc.nes.h $B/dmadata_table_spec.h
    python3 ${./oot-sequence-sizes.py} $V $B/assets/audio/sequence_sizes.h

    sdlflags="$($PKG_CONFIG --cflags sdl) -D_REENTRANT -D_FILE_OFFSET_BITS=64"
    hh() {
      make -j$NIX_BUILD_CORES ${lib.escapeShellArgs makeFlags} SHELL=$(command -v bash) \
        "SDL_CFLAGS=$sdlflags" "SDL_LIBS=$($PKG_CONFIG --libs sdl) -lrt" "$@"
    }
    # the asset tables' rule names two files, so a parallel make runs it twice
    # at once and the runs overwrite each other: build it alone first
    hh build/hh-gen/oot_psp_asset_segments.S
    hh
    [ "$(tail -c 4 build/hh-miyoo/oot_recipes.bin)" = HHRC ]
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    # oot_recipes.bin is found next to /proc/self/exe
    install -D -m 755 build/hh-miyoo/oot $out/libexec/miyoo64/oot/oot
    install -D -m 644 build/hh-miyoo/oot_recipes.bin $out/libexec/miyoo64/oot/oot_recipes.bin

    mkdir -p $out/share/chutney/launch/App/OcarinaOfTime
    substitute ${./oot-launch.sh} $out/share/chutney/launch/App/OcarinaOfTime/launch.sh \
      --subst-var-by exe $out/libexec/miyoo64/oot/oot
    chmod 755 $out/share/chutney/launch/App/OcarinaOfTime/launch.sh

    A=$out/share/chutney/apps/App/OcarinaOfTime
    install -D -m 644 ../miyoo/icon.png $A/icon.png
    sed -e 's/@TITLE@/Ocarina of Time/' -e 's/@ROMNAME@/Ocarina of Time (USA 1.0)/' ../miyoo/templates/app_config.json > $A/config.json
    runHook postInstall
  '';

  # embedded.bin and the asset pack are the ROM's data: they must never reach $out
  postInstall = ''
    if find $out -name 'embedded.bin' -o -name 'oot_psp_assets.bin' -o -name '*.z64' | grep .; then echo "ROM data in \$out"; exit 1; fi
  '' + lib.optionalString ubsan ''
    # UBSan's source locations name arm_neon.h inside the compiler
    remove-references-to -t ${stdenv.cc.cc} $out/libexec/miyoo64/oot/oot
  '';
}
