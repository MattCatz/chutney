{ stdenv
, autoPatchelfHook
, onionSrc
}:

# Miyoo's prebuilt programs, rewired to the store's glibc so nothing runs
# against the rootfs copies. This directory has what only the 0628 firmware
# carries.
#   bin/                   axp_test (eb5510f4…) and tinymix (788ede12…,
#                          tinyalsa built in) from the firmware;
#                          riu_r, the register reader read_uuid runs, built
#                          here (riu_r.c): Miyoo's needs /dev/msys
#   share/miyoo/app/       the fonts, lang/, skin/ and sound/ Onion's applets
#                          fall back to
stdenv.mkDerivation {
  pname = "miyoo-blobs";
  version = "0628";   # stock firmware 202306282130

  src = onionSrc;
  dontConfigure = true;
  buildPhase = ''
    $CC -O2 -Wall -o riu_r ${./riu_r.c}
  '';
  dontStrip = true;

  buildInputs = [ stdenv.cc.cc.lib ];
  nativeBuildInputs = [ autoPatchelfHook ];

  installPhase = ''
    runHook preInstall
    M=static/build/miyoo
    mkdir -p $out/bin $out/share/miyoo/app
    install -m 755 ${./axp_test} $out/bin/axp_test
    install -m 755 riu_r $out/bin/riu_r
    install -m 755 ${./tinymix} $out/bin/tinymix
    cp -r $M/app/lang $M/app/skin $M/app/sound $M/app/Exo-2-Bold-Italic.ttf $M/app/wqy-microhei.ttc \
      $out/share/miyoo/app/
    runHook postInstall
  '';
}
