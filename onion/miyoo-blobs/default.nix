{ stdenv
, autoPatchelfHook
, onionSrc
, libmi
}:

# Miyoo's and Onion's prebuilt programs, rewired to the store's glibc and
# libmi so nothing runs against the rootfs copies. Onion's static/build/miyoo
# carries three of Miyoo's programs; this directory has what only the 0628
# firmware carries.
#   lib/libnl-tiny.so      for wpa_supplicant
#   bin/                   wpa_supplicant, wpa_cli (Miyoo),
#                          axp_test (eb5510f4…) and
#                          riu_r (b0274f75…, /config's register reader, for
#                          read_uuid) and tinymix (788ede12…, tinyalsa built
#                          in) from the firmware, freemma (Onion)
#   share/miyoo/app/       the fonts, lang/, skin/ and sound/ Onion's applets
#                          fall back to
stdenv.mkDerivation {
  pname = "miyoo-blobs";
  version = "0628";   # stock firmware 202306282130

  src = onionSrc;
  dontConfigure = true;
  dontBuild = true;
  dontStrip = true;

  buildInputs = [ libmi stdenv.cc.cc.lib ];
  nativeBuildInputs = [ autoPatchelfHook ];

  installPhase = ''
    runHook preInstall
    M=static/build/miyoo
    B=static/build/.tmp_update/bin
    mkdir -p $out/lib $out/bin $out/share/miyoo/app
    install -m 755 -t $out/lib $M/lib/libnl-tiny.so
    install -m 755 -t $out/bin $M/app/wpa_supplicant $M/app/wpa_cli $B/freemma
    install -m 755 ${./axp_test} $out/bin/axp_test
    install -m 755 ${./riu_r} $out/bin/riu_r
    install -m 755 ${./tinymix} $out/bin/tinymix
    cp -r $M/app/lang $M/app/skin $M/app/sound $M/app/Exo-2-Bold-Italic.ttf $M/app/wqy-microhei.ttc \
      $out/share/miyoo/app/
    runHook postInstall
  '';
}
