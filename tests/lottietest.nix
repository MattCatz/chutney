{ stdenv, pkg-config, lvgl }:

# Probe for lv_lottie on the unit: lottietest.json played on the KMS display. Not in the profile.
stdenv.mkDerivation {
  pname = "lottietest";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -DLOTTIE_JSON=\"$out/share/lottietest/lottietest.json\" -o lottietest lottietest.c $($PKG_CONFIG --cflags --libs lvgl)
  '';
  installPhase = ''
    install -D -m 755 lottietest $out/bin/lottietest
    install -D -m 644 lottietest.json $out/share/lottietest/lottietest.json
  '';
}
