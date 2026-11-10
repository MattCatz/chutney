{ stdenv, pkg-config, lvgl, libpng, cjson, curlMinimal, cacert
, s6
, onion
, deps
, retroarchSrc   # RetroArch's rcheevos, so the scraper hashes as RetroArch does
, platforms
}:

# The Covers view launcher. It takes DRM master, so nothing else may hold the screen.
let
  curl = curlMinimal.override { gssSupport = false; scpSupport = false; };
  rc = "${retroarchSrc}/deps/rcheevos";
  lrc = "${retroarchSrc}/libretro-common";
in
stdenv.mkDerivation {
  pname = "covers";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl libpng cjson curl ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
      -DSHUTDOWN=\"${onion}/bin/shutdown\" -DLANG_DIR=\"${deps}/share/miyoo/app/lang\" \
      -DSCRIPT_DIR=\"${onion}/share/chutney/script\" -DAXP=\"${onion}/bin/axp\" \
      -DS6_BIN=\"${s6}/bin\" -DCORES_DIR=\"${deps}/lib/retroarch/cores\" \
      -DCORE_INFO_DIR=\"${deps}/share/retroarch/cores\" -DSEVENZIP=\"${deps}/bin/7z\" \
      -DRETROARCH_APP=\"${onion}/share/chutney/launch/App/RetroArch/launch.sh\" \
      -DSCRAPER=\"$out/bin/scraper\" -DPLATFORMS=\"${platforms}\" \
      -o covers covers.c game.c gamemenu.c kb.c plat.c settings.c tweaks.c wifi.c $($PKG_CONFIG --cflags --libs lvgl libpng libcjson) -lm -pthread

    # rcheevos' own warnings are not ours
    for f in ${rc}/src/rhash/{hash,hash_rom,hash_disc,hash_zip,cdreader}.c ${rc}/src/rc_compat.c ${lrc}/utils/md5.c; do
      $CC -O2 -std=gnu11 -w -DRC_HASH_NO_ENCRYPTED -I${rc}/include -I${lrc}/include -c $f -o $(basename $(dirname $f))_$(basename $f .c).o
    done
    $CC -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
      -DSEVENZIP=\"${deps}/bin/7z\" -DCA_BUNDLE=\"${cacert}/etc/ssl/certs/ca-bundle.crt\" \
      -DRC_HASH_NO_ENCRYPTED -DPLATFORMS=\"${platforms}\" -I${rc}/include -I${lrc}/include \
      -o scraper scraper.c plat.c *.o $($PKG_CONFIG --cflags --libs libcjson libcurl)
  '';
  installPhase = ''
    install -D -m 755 covers $out/bin/covers
    install -D -m 755 scraper $out/bin/scraper
  '';
}
