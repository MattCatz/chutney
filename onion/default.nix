{ lib
, stdenv
, buildPackages
, file
, onionSrc
, deps
, cjson
, libpng
, libjpeg
, sqlite
, SDL
, SDL_image
, SDL_ttf
, SDL_gfx
, SDL_mixer
, pkg-config
, zlib
}:

# Onion's C applets and the part of its shell side something runs, every
# code path pinned to the store (pin.py).
let
  applets = [
    "axp" "cpuclock" "infoPanel" "playActivity" "prompt" "read_uuid"
  ];

  # What Onion's code calls that the store does not carry; it stays "not
  # found".
  absent = [ "parasyte" "lib/parasyte" "lib/retroarch/cores/*" "share/chutney/res/search_config.json" ];
in
stdenv.mkDerivation {
  pname = "onion";
  version = "3cdfc884";

  src = onionSrc;
  # blue_light.sh check: the filter left on (.blfOn) when there is no
  # schedule, for the blue-light boot service.
  patches = [ ./runtime/blue-light-check.patch ./runtime/screen-recorder-colortemp.patch
              ./runtime/cpuclock-cpufreq.patch ];

  nativeBuildInputs = [ file pkg-config buildPackages.python3 ];
  buildInputs = [ SDL SDL_image SDL_ttf SDL_gfx SDL_mixer cjson sqlite libpng libjpeg zlib ];
  # Onion's C predates GCC 14 making these errors (pngScale.c lacks <string.h>)
  # Onion's own include/ carries the shmvar.h its applets expect.
  env.NIX_CFLAGS_COMPILE = "-I${onionSrc}/include -Wno-error=implicit-function-declaration -Wno-error=int-conversion";
  dontConfigure = true;
  # The scripts are the device's: #!/bin/sh is the rootfs's shell.
  dontPatchShebangs = true;

  # Onion's config.mk links every applet against SDL, SDL_image and SDL_ttf
  # (and libstdc++) whether it uses them or not. --as-needed only affects
  # libraries after it, so it has to lead LDFLAGS, not trail them.
  postPatch = ''
    sed -i 's|^LDFLAGS := $(LDFLAGS) -L../../lib|LDFLAGS := -Wl,--as-needed $(LDFLAGS) -L../../lib|' src/common/config.mk
    grep -q -- '--as-needed' src/common/config.mk
    # read_uuid calls nothing in mi_sys
    sed -i 's/ -lmi_sys//' src/read_uuid/Makefile
    ! grep -q -- '-lmi_' src/read_uuid/Makefile
    find src -name '*.[ch]' -exec sed -E -i -f ${./applets/c-paths.sed} {} +
    if grep -rnE 'LD_PRELOAD=|/customer/|\.tmp_update/(bin|script|res|onionVersion)|PackageManager/data|miyoo/(lib|app/\.\.)|"res/|[" ]\./bin/|"\./script"' --include='*.[ch]' src; then
      echo "card code paths left (above)"; exit 1
    fi
  '';

  # The shell side and the applets' wrappers go into $out first: pin.py
  # resolves the applets' paths against it before they are compiled.
  buildPhase = ''
    runHook preBuild
    T=$out/share/chutney
    B=static/build/.tmp_update
    mkdir -p $T/script/network $T/res $T/launch $out/bin

    # What covers, osd, the services and the launchers below run, and what
    # those load from res.
    for s in blue_light lcdvolt log reset_list screen_recorder; do
      install -m 755 $B/script/$s.sh $T/script/
    done
    for r in miyoo283_system.json miyoo354_system.json rec.png toggle-on.png toggle-off.png; do
      install -m 644 $B/res/$r $T/res/
    done
    sed "s#@out@#$out#g" ${./runtime/shutdown.sh} > $out/bin/shutdown

    # games launch by packages/platforms, not by Onion's Emu scripts
    for p in "static/packages/App/RetroArch (Shortcut)/"; do
      if find "$p" -type f -print0 | xargs -0 file -b | grep ELF > /dev/null; then
        echo "left out (prebuilt binaries): $p"
        continue
      fi
      (cd "$p" && find . -type f -name '*.sh') | while read -r f; do
        rel=''${f#./}
        if [ -e "$T/launch/$rel" ]; then echo "two packages provide $rel"; exit 1; fi
        install -D -m 755 "$p$rel" "$T/launch/$rel"
      done
    done
    # launchers run from the store, but their directory is the card's
    (cd $T/launch && find . -type f -name '*.sh') | while read -r f; do
      rel=''${f#./}
      sed -E -i "s#dirname \"?\\\$0\"?#dirname \"/mnt/SDCARD/$rel\"#g" "$T/launch/$rel"
    done

    find $T $out/bin -type f -print0 | while IFS= read -r -d "" f; do
      case "$(file -b --mime-encoding "$f")" in binary) continue ;; esac
      sed -E -i -f ${./runtime/shell-paths.sed} "$f"
    done
    # Onion's git does not mark its scripts executable (the FAT ignores modes);
    # some have no #! line and rely on the shell running them as scripts
    find $T $out/bin -type f -print0 | while IFS= read -r -d "" f; do
      case "$f" in *.sh) chmod 755 "$f"; continue ;; esac
      head -c2 "$f" | grep -q '^#!' && chmod 755 "$f"
    done
    for c in reboot poweroff halt; do install -m 755 ${./runtime/power.sh} $out/bin/$c; done

    # There is no audioserver: sound is the kernel's (msc313-bach) and
    # nothing holds the device for a launcher to take, so the script
    # launchers call to free it does nothing.
    printf '#!/bin/sh\nexit 0\n' > $T/script/stop_audioserver.sh
    install -m 755 ${./runtime/network-sync.sh} $T/script/network/network-sync.sh
    install -m 755 ${./runtime/network-event.sh} $T/script/network/network-event.sh
    install -m 755 ${./runtime/update_networking.sh} $T/script/network/update_networking.sh

    # The stock init and /etc/profile (ssh sessions) export Miyoo's
    # LD_LIBRARY_PATH; a store binary must not see it or it loads the stock
    # glibc. The wrapper has to be the device's own /bin/sh: a
    # nix-built wrapper would itself die on that LD_LIBRARY_PATH. The binary
    # keeps its name under libexec, since keymon and the scripts find
    # processes by name.
    for a in ${toString applets}; do
      substitute ${./store-wrapper.sh} $out/bin/$a --subst-var-by exe $out/libexec/onion/$a
      chmod 755 $out/bin/$a
    done

    # every store path, now that $out has its layout; of the C, only what
    # the applets compile
    find $T $out/bin src/common ${lib.concatMapStringsSep " " (a: "src/${a}") applets} -type f \
        \( -path 'src/*' -a -name '*.[ch]' -o ! -path 'src/*' \) -print0 \
      | while IFS= read -r -d "" f; do
          case "$(file -b --mime-encoding "$f")" in binary) continue ;; esac
          printf '%s\0' "$f"
        done | xargs -0 python3 ${./pin.py} $out ${deps} "${toString absent}"

    # PLATFORM=miyoomini selects the 640x480 Mini (Plus) geometry; its
    # -Wl,-rpath=$(LIB) would put Onion's FAT lib dir ahead of the store, so
    # LIB is pointed at nothing. No applet calls libshmvar.
    for a in ${toString applets}; do
      make -C src/$a PLATFORM=miyoomini LIB=/nix/var/empty INCLUDE_SHMVAR=
    done
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    for a in ${toString applets}; do
      install -D src/$a/$a $out/libexec/onion/$a
    done

    if grep -rnE 'LD_PRELOAD=|/customer/|LD_LIBRARY_PATH=|(\$sysdir|\.tmp_update)/(bin|script|res|lib|onionVersion)|\$miyoodir/lib|miyoo/lib|miyoo/app/(\.\.|audioserver|wpa_)|RetroArch/retroarch( |"|$)|\.retroarch/cores|(^|[ ;"(])\./(bin|script|retroarch)( |/|$)' \
        $T $out/bin | grep -v 'https://'; then
      echo "card code paths left (above)"; exit 1
    fi
    if grep -rn /nix/profile $out; then
      echo "profile paths left (above)"; exit 1
    fi
    runHook postInstall
  '';
}
