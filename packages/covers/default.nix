{ stdenv, pkg-config, lvgl, libpng, cjson
, onion      # shutdown, axp and the scripts Tweaks runs
, deps        # onion-deps: Miyoo's language files
}:

# The Covers view launcher, runtime.sh's in place of MainUI. It takes DRM
# master, so nothing else may hold the screen.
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
      -o covers covers.c settings.c tweaks.c wifi.c $($PKG_CONFIG --cflags --libs lvgl libpng libcjson) -lm -pthread
  '';
  installPhase = ''
    install -D -m 755 covers $out/bin/covers
  '';
}
