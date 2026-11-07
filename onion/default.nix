{ lib
, stdenv
, buildPackages
, file
, onionSrc
, searchFilterSrc   # the Search app's launcher and data
, deps             # onion-deps: everything Onion calls that is not Onion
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
, libmi
}:

# Onion from the store, in one output: its C applets, its shell side
# (scripts, resources, the package launchers and the Package Manager's
# package data). The applets run the scripts and the scripts run the
# Onion's C applets and the part of its shell side something runs, every
# code path pinned to the store (pin.py).
# the card keeps data and the launcher shims the Package Manager copies from
# the package data, which go through /nix/profile since they outlive a store
# generation. Packages that ship prebuilt binaries are left out until those
# are built here.
let
  applets = [
    "axp" "cpuclock" "infoPanel" "playActivity" "prompt" "read_uuid" "themeSwitcher"
  ];

  # What Onion's code calls that the store does not carry; it stays "not
  # found".
  # stays "not found" as on a card without it. Programs and libraries of
  # packages with prebuilt binaries, cores not built yet, the applets
  # nothing that runs calls (only Onion's apps, OTA, scraper, netplay and
  # MainUI scripts do), and previous_version.txt, which Onion writes at run
  # time beside its version.
  absent = [ "adv" "batteryMonitorUI" "bootScreen" "clock" "detectKey" "dnsmasq" "easter"
             "gameNameList" "green" "hostapd" "hostapd_cli" "imgpop" "installUI" "jpg2png"
             "kbinput" "mainUiBatPerc" "packageManager" "pippi" "playActivityUI" "pngScale"
             "pressMenu2Kill" "randomGamePicker" "renameRom" "sendkeys" "sendUDP" "setState"
             "tree" "tweaks"
             "parasyte" "samba" "st" "vncserver"
             "lib/parasyte" "lib/retroarch/cores/*" "share/chutney/onionVersion/previous_version.txt" ];
in
stdenv.mkDerivation {
  pname = "onion";
  version = "3cdfc884";

  src = onionSrc;
  # Game core option (GLO): cores and .info files from the store, the
  # default core from the store script behind the card's launcher shim.
  # blue_light.sh check: the filter left on (.blfOn) when there is no
  # schedule, for the blue-light boot service.
  patches = [
    ./runtime/game-list-options.patch ./runtime/blue-light-check.patch
    ./runtime/screen-recorder-colortemp.patch
  ];

  nativeBuildInputs = [ file pkg-config buildPackages.python3 ];
  buildInputs = [ SDL SDL_image SDL_ttf SDL_gfx SDL_mixer cjson libmi sqlite libpng libjpeg zlib ];   # libmi also carries libshmvar
  # Onion's C predates GCC 14 making these errors (pngScale.c lacks <string.h>)
  # Onion's own include/ carries the shmvar.h its applets expect (newer
  # than the toolchain tarball's); -I beats the -isystem of buildInputs.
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
    mkdir -p $T/script $T/res $T/onionVersion $T/launch $T/packages $out/bin

    cp -r $B/script/. $T/script/
    rm -rf $T/script/scraper/launchbox_database   # 31 MB of scraper databases
    cp -r $B/res/. $T/res/
    for d in src/*/res; do cp -r $d/. $T/res/; done
    # SearchFilter's, which Onion's Makefile merges into .tmp_update
    cp -r ${searchFilterSrc}/src/static/build/.tmp_update/res/. $T/res/
    chmod -R u+w $T/res
    for d in src/*/script; do cp -r $d/. $T/script/; done
    cp -r $B/onionVersion/. $T/onionVersion/
    echo -n "v4.4.0-chutney" > $T/onionVersion/version.txt
    sed "s#@out@#$out#g" ${./runtime/shutdown.sh} > $out/bin/shutdown

    # what Onion's Makefile copies from SearchFilter's build into the package
    cp -r ${searchFilterSrc}/src/static/build/App/Search/. "static/packages/App/Search (Find your games)/App/Search/"
    chmod -R u+w "static/packages/App/Search (Find your games)/App/Search"

    # Package data with each launcher script replaced by a shim; the real
    # script goes to launch/<path on the card>. The Package Manager copies
    # package data to the card, so the shim names /nix/profile.
    shim() { printf '#!/bin/sh\nexec %s "$@"\n' "/nix/profile/share/chutney/launch/$1"; }
    for t in App Emu RApp; do
      for p in static/packages/$t/*/; do
        if find "$p" -type f -print0 | xargs -0 file -b | grep ELF > /dev/null; then
          echo "left out (prebuilt binaries): $p"
          continue
        fi
        P="$T/packages/$t/$(basename "$p")"
        mkdir -p "$P"
        cp -r "$p". "$P/"
        (cd "$P" && find . -type f -name '*.sh') | while read -r f; do
          rel=''${f#./}
          if [ -e "$T/launch/$rel" ]; then echo "two packages provide $rel"; exit 1; fi
          install -D -m 755 "$P/$rel" "$T/launch/$rel"
          shim "$rel" > "$P/$rel"
        done
      done
    done
    for f in static/build/App/PackageManager/launch.sh static/build/App/romscripts/*.sh; do
      install -D -m 755 "$f" "$T/launch/''${f#static/build/}"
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

    # There is no audioserver: sound is the kernel's (device/chutney-snd) and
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

    # every store path, now that $out has its layout; the package data goes
    # to the card and keeps /nix/profile
    find $T $out/bin src -type f ! -path "$T/packages/*" \( -path 'src/*' -a -name '*.[ch]' -o ! -path 'src/*' \) -print0 \
      | while IFS= read -r -d "" f; do
          case "$(file -b --mime-encoding "$f")" in binary) continue ;; esac
          printf '%s\0' "$f"
        done | xargs -0 python3 ${./pin.py} $out ${deps} "${toString absent}"
    if grep -rnE '@(onion|deps|bin|path)@' $T/packages; then echo "placeholders in package data (above)"; exit 1; fi

    # PLATFORM=miyoomini selects the 640x480 Mini (Plus) geometry and links
    # libshmvar; its -Wl,-rpath=$(LIB) would put Onion's FAT lib dir ahead of
    # the store, so LIB is pointed at nothing.
    for a in ${toString applets}; do
      make -C src/$a PLATFORM=miyoomini LIB=/nix/var/empty
    done
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    for a in ${toString applets}; do
      install -D src/$a/$a $out/libexec/onion/$a
    done

    # no card code path survives, and the profile only where card data names it
    if grep -rnE 'LD_PRELOAD=|/customer/|LD_LIBRARY_PATH=|(\$sysdir|\.tmp_update)/(bin|script|res|lib|onionVersion)|\$miyoodir/lib|miyoo/lib|miyoo/app/(\.\.|audioserver|wpa_)|RetroArch/retroarch( |"|$)|\.retroarch/cores|(^|[ ;"(])\./(bin|script|retroarch)( |/|$)' \
        $T $out/bin --exclude-dir=packages | grep -v 'https://'; then
      echo "card code paths left (above)"; exit 1
    fi
    if grep -rn /nix/profile $out --exclude-dir=packages; then
      echo "profile paths left (above)"; exit 1
    fi
    runHook postInstall
  '';
}
