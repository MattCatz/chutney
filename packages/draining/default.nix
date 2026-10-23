{ stdenv, pkg-config, lvgl, buildPackages }:

# The shutdown screen: the chutney pot draining, chutney-pot.svg turned
# into a one-shot Lottie animation by the charging screen's converter in
# its drain mode (packages/charging/svg2lottie.py) and played by LVGL's
# lv_lottie on the KMS display (draining.c). runtime.sh runs it where
# Onion showed bootScreen's End screens (onion/runtime/runtime.sh,
# check_off_order). Wrapped as the applets are: a store binary must not
# see Miyoo's LD_LIBRARY_PATH (onion/store-wrapper.sh).
stdenv.mkDerivation {
  pname = "draining";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config buildPackages.python3 ];
  buildInputs = [ lvgl ];
  buildPhase = ''
    runHook preBuild
    python3 ${../charging/svg2lottie.py} ${../charging/chutney-pot.svg} chutney-drain.json drain
    $CC -O2 -Wall -Wextra -std=gnu11 -DPOT_JSON=\"$out/share/draining/chutney-drain.json\" \
      -o draining draining.c $($PKG_CONFIG --cflags --libs lvgl)
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -D -m 755 draining $out/libexec/draining/draining
    install -D -m 644 chutney-drain.json $out/share/draining/chutney-drain.json
    mkdir -p $out/bin
    substitute ${../../onion/store-wrapper.sh} $out/bin/draining --subst-var-by exe $out/libexec/draining/draining
    chmod 755 $out/bin/draining
    runHook postInstall
  '';
}
