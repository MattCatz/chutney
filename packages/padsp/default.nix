{ stdenv
, autoPatchelfHook
, onionSrc
, libmi
}:

# Miyoo's OSS shim (md5 9860b43e…, Onion's static/build/miyoo/lib copy):
# intercepts /dev/dsp and talks to audioserver over its /tmp FIFOs. Programs
# that make sound carry it as their first DT_NEEDED (RetroArch, MainUI, the
# SDL_mixer applets) so it interposes libc's open/ioctl/write; it is never
# set through LD_PRELOAD, which would hand it to the rootfs busybox too.
stdenv.mkDerivation {
  pname = "libpadsp";
  version = "0628";

  src = onionSrc;
  dontConfigure = true;
  dontBuild = true;
  dontStrip = true;

  buildInputs = [ libmi stdenv.cc.cc.lib ];
  nativeBuildInputs = [ autoPatchelfHook ];

  installPhase = ''
    runHook preInstall
    install -D -m 755 static/build/miyoo/lib/libpadsp.so $out/lib/libpadsp.so
    runHook postInstall
  '';
}
