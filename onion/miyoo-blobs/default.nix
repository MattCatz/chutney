{ stdenv
, autoPatchelfHook
, buildPackages
, onionSrc
, libmi
, zlib
, libmad
, libgamename   # Onion's, built in onion/applets
, mainuiShim    # MainUI's SDL 1.2 habits on sdl12-compat (packages/mainui-shim)
, SDL, SDL_image, SDL_ttf, SDL_mixer, freetype
}:

# Miyoo's and Onion's prebuilt programs, rewired to the store's glibc, libmi
# and SDL 1.2 stack (sdl12-compat over our SDL3) so nothing runs against the
# rootfs copies. Onion's static/build/miyoo carries three of Miyoo's programs;
# this directory has what only the 0628 firmware carries.
#   lib/librsautil.so      Miyoo's, for MainUI (nothing builds it)
#   lib/libnl-tiny.so      for wpa_supplicant
#   libexec/mainui/354-*/MainUI
#                          Onion's patched MainUI, clean and expert, with
#                          mainui-shim ahead of libSDL in its DT_NEEDED
#                          (opaque screen blits; its SDL audio is alsa-lib
#                          on chutney_snd), and its
#                          Wi-Fi commands asking s6 through
#                          `net` (mainui-net.py), and no half-second sleep
#                          on exit (mainui-exit.py). The process must be
#                          named MainUI: keymon finds it so.
#   bin/                   wpa_supplicant, wpa_cli (Miyoo),
#                          axp_test (eb5510f4…) and
#                          riu_r (b0274f75…, /config's register reader, for
#                          read_uuid) and tinymix (788ede12…, tinyalsa built
#                          in; MainUI sets the volume with `tinymix set 6`)
#                          from the firmware, freemma (Onion)
#   share/miyoo/app/       the fonts, lang/, skin/ and sound/ Onion's applets
#                          fall back to
stdenv.mkDerivation {
  pname = "miyoo-blobs";
  version = "0628";   # stock firmware 202306282130

  src = onionSrc;
  dontConfigure = true;
  dontBuild = true;
  dontStrip = true;

  buildInputs = [ libmi zlib libmad libgamename stdenv.cc.cc.lib SDL SDL_image SDL_ttf SDL_mixer freetype mainuiShim ];
  nativeBuildInputs = [ autoPatchelfHook buildPackages.python3 ];

  installPhase = ''
    runHook preInstall
    M=static/build/miyoo
    B=static/build/.tmp_update/bin
    mkdir -p $out/lib $out/bin $out/share/miyoo/app
    install -m 755 -t $out/lib $M/lib/librsautil.so $M/lib/libnl-tiny.so
    install -m 755 -t $out/bin $M/app/wpa_supplicant $M/app/wpa_cli $B/freemma
    install -m 755 ${./axp_test} $out/bin/axp_test
    install -m 755 ${./riu_r} $out/bin/riu_r
    install -m 755 ${./tinymix} $out/bin/tinymix
    for m in clean expert; do
      install -D -m 755 $B/MainUI-354-$m $out/libexec/mainui/354-$m/MainUI
      patchelf --add-needed ${mainuiShim}/lib/libmainui-shim.so $out/libexec/mainui/354-$m/MainUI
      python3 ${./mainui-net.py} $out/libexec/mainui/354-$m/MainUI
      python3 ${./mainui-exit.py} $out/libexec/mainui/354-$m/MainUI
    done
    cp -r $M/app/lang $M/app/skin $M/app/sound $M/app/Exo-2-Bold-Italic.ttf $M/app/wqy-microhei.ttc \
      $out/share/miyoo/app/
    runHook postInstall
  '';
}
