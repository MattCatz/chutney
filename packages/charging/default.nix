{ stdenv, pkg-config, lvgl, buildPackages }:

# Wrapped: a store binary must not see Miyoo's LD_LIBRARY_PATH.
stdenv.mkDerivation {
  pname = "charging";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config buildPackages.python3 ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    runHook preBuild
    python3 svg2lottie.py chutney-pot.svg chutney-pot.json
    $CC -O2 -Wall -Wextra -std=gnu11 -DPOT_JSON=\"$out/share/charging/chutney-pot.json\" \
      -o charging charging.c $($PKG_CONFIG --cflags --libs lvgl)
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -D -m 755 charging $out/libexec/charging/charging
    install -D -m 644 chutney-pot.json $out/share/charging/chutney-pot.json
    mkdir -p $out/bin
    substitute ${../../onion/store-wrapper.sh} $out/bin/charging --subst-var-by exe $out/libexec/charging/charging
    chmod 755 $out/bin/charging
    runHook postInstall
  '';
}
