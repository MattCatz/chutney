{ stdenv, pkg-config, lvgl, linuxHeaders }:

# chutney_drm overlay display probe (overlaytest.c): batmon's icon through
# LVGL's overlay display, run on the unit, not part of the profile.
stdenv.mkDerivation {
  pname = "overlaytest";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl linuxHeaders ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -o overlaytest overlaytest.c $($PKG_CONFIG --cflags --libs lvgl)
  '';
  installPhase = ''
    install -D -m 755 overlaytest $out/bin/overlaytest
  '';
}
