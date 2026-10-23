{ stdenv, pkg-config, lvgl }:

# Smoke test for LVGL's display driver: run on the unit, not part of the profile.
stdenv.mkDerivation {
  pname = "lvgltest";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -o lvgltest lvgltest.c $($PKG_CONFIG --cflags --libs lvgl)
  '';
  installPhase = ''
    install -D -m 755 lvgltest $out/bin/lvgltest
  '';
}
