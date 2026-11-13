{ stdenv, pkg-config, lvgl, buildPackages }:

# Wrapped: a store binary must not see Miyoo's LD_LIBRARY_PATH.
stdenv.mkDerivation {
  pname = "pot";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config buildPackages.python3 ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    runHook preBuild
    python3 svg2lottie.py chutney-pot.svg chutney-charge.json
    python3 svg2lottie.py chutney-pot.svg chutney-drain.json drain
    python3 svg2lottie.py chutney-pot.svg chutney-pending.json pending
    $CC -O2 -Wall -Wextra -std=gnu11 -DPOT_SHARE=\"$out/share/pot\" \
      -o pot pot.c $($PKG_CONFIG --cflags --libs lvgl)
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -D -m 755 pot $out/libexec/pot/pot
    install -D -m 644 -t $out/share/pot chutney-charge.json chutney-drain.json chutney-pending.json
    mkdir -p $out/bin
    substitute ${../../onion/store-wrapper.sh} $out/bin/pot --subst-var-by exe $out/libexec/pot/pot
    chmod 755 $out/bin/pot
    runHook postInstall
  '';
}
