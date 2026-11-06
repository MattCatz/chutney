{ stdenv, pkg-config, lvgl, libpng, cjson
, s6
, onion
, deps
, retroarchSrc   # RetroArch's rcheevos, so the scraper hashes as RetroArch does
, platforms
}:

# The Covers view launcher. It takes DRM master, so nothing else may hold the screen.
# games service (onion/services), or runtime.sh's in place of MainUI. It
# takes DRM master, so nothing else may hold the screen.
stdenv.mkDerivation {
  pname = "covers";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl libpng cjson ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
      -DSHUTDOWN=\"${onion}/bin/shutdown\" -DLANG_DIR=\"${deps}/share/miyoo/app/lang\" \
      -DSCRIPT_DIR=\"${onion}/share/chutney/script\" -DAXP=\"${onion}/bin/axp\" \
      -DS6_BIN=\"${s6}/bin\" -DCORES_DIR=\"${deps}/lib/retroarch/cores\" \
      -DCORE_INFO_DIR=\"${deps}/share/retroarch/cores\" -DSEVENZIP=\"${deps}/bin/7z\" \
      -DRETROARCH_APP=\"${onion}/share/chutney/launch/App/RetroArch/launch.sh\" \
      -o covers covers.c game.c gamemenu.c settings.c tweaks.c wifi.c $($PKG_CONFIG --cflags --libs lvgl libpng libcjson) -lm -pthread
  '';
  installPhase = ''
    install -D -m 755 covers $out/bin/covers
  '';
}
