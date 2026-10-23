{ runCommand
, python3
, libjpeg
, buildPackages
}:

# U-Boot's K101 entry carries chutney_drm's panel timing so that chutney_drm
# has nothing to change. The panel is told to scan upside down, so every screen
# is stored upright: the stock upgrade screens are turned around (jpegtran).
runCommand "chutney-logo" { nativeBuildInputs = [ (python3.withPackages (p: [ p.pillow ])) libjpeg ]; } ''
  mkdir -p $out
  python3 ${./emptypot.py} ${./boot.jpg} empty.jpg $out/logo.argb
  jpegtran -rotate 180 -perfect -outfile upgrade.jpg ${./upgrade.jpg}
  jpegtran -rotate 180 -perfect -outfile super-upgrade.jpg ${./super-upgrade.jpg}
  # panel_k101.h for the build machine: its two pointers as u32, and the name
  # string, which the dump does not carry, left out
  mkdir video
  printf '#define MIPI_DCS_%s\n' 'SOFT_RESET 0x01' 'EXIT_SLEEP_MODE 0x11' \
    'SET_DISPLAY_ON 0x29' 'SET_ADDRESS_MODE 0x36' > video/mipi_display.h
  sed -e 's/const char \*name;/u32 name;/' -e 's/u8 \*pu8CmdBuf;/u32 pu8CmdBuf;/' \
    -e '/\.name = "K101_IM2BVL",/d' ${../chutney-drm/panel_k101.h} > panel_k101.h
  ${buildPackages.stdenv.cc}/bin/cc -O -Wall -I. -o k101dump ${./k101dump.c}
  ./k101dump k101.bin
  python3 ${./mklogo.py} $out/logo.img ${./disp.bin} k101.bin empty.jpg upgrade.jpg super-upgrade.jpg
''
