{ stdenv
, pkg-config
, lvgl
, cjson
, sqlite
, libpng
, font-awesome
, s6
, onion
, deps
, platforms
}:

# keymon, batmon and the game switcher as one daemon on the overlay plane (osd.md)
stdenv.mkDerivation {
  pname = "osd";
  version = "0.1";
  src = ./src;

  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl cjson sqlite libpng ];

  buildPhase = ''
    runHook preBuild
    CF="-O2 -Wall -Wextra -Wno-unused-parameter -std=gnu11 -I. $($PKG_CONFIG --cflags lvgl libcjson sqlite3 libpng)"
    CF="$CF -DFALLBACK_FONT_PATH=\"${deps}/share/miyoo/app/Exo-2-Bold-Italic.ttf\" -DLANG_FALLBACK_DIR=\"${deps}/share/miyoo/app/lang\""
    CF="$CF -DFA_DIR=\"$out/share/osd/fonts\" -DSCRIPT_DIR=\"${onion}/share/chutney/script\" -DS6_BIN=\"${s6}/bin\""
    CF="$CF -DLIBRETRO_INFO_DIR=\"${deps}/share/retroarch/cores\" -DPLATFORMS=\"${platforms}\""
    fail=0
    for f in *.c; do $CC $CF -c $f -o ''${f%.c}.o || fail=1; done
    [ $fail = 0 ]
    $CC -o osd *.o $($PKG_CONFIG --libs lvgl libcjson sqlite3 libpng) -lm -lpthread
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -D -m 755 osd $out/libexec/osd/osd
    install -D -m 644 -t $out/share/osd/fonts ${font-awesome.src}/webfonts/fa-regular-400.ttf ${font-awesome.src}/webfonts/fa-solid-900.ttf
    runHook postInstall
  '';
}
