{ stdenv, pkg-config, lvgl }:

# Needs the wpa_supplicant and udhcpc services up.
stdenv.mkDerivation {
  pname = "bootstrap-gui";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -o bootstrap-gui bootstrap-gui.c $($PKG_CONFIG --cflags --libs lvgl)
  '';
  installPhase = ''
    install -D -m 755 bootstrap-gui $out/bin/bootstrap-gui
  '';
}
