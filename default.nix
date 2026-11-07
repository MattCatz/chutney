{ onionSrc ? null
, achdSrc ? ../achivmentsd   # a sibling checkout: the repo is private
, mk64Debug ? false   # for perf's DWARF call graphs
, nixpkgs ? fetchTarball {   # nixos-25.05 at 2026-10-10; pinned so builds and the cachix cache agree
    url = "https://github.com/NixOS/nixpkgs/archive/ac62194c3917d5f474c1a844b6fd6da2db95077d.tar.gz";
    sha256 = "0v6bd1xk8a2aal83karlvc853x44dg1n4nk08jg3dajqyy0s98np";
  }
}:

let
  nativePkgs = import nixpkgs {
    config.permittedInsecurePackages = [ "python-2.7.18.8" ];   # the 4.9 kernel's build scripts
  };
  crossPkgs = import nixpkgs {
    # The one target: the Miyoo Mini Plus's SigmaStar SSD202D, dual Cortex-A7
    # with NEON-VFPv4. GCC is built with these as its defaults, so every
    # derivation is tuned for it without per-package flags.
    crossSystem = {
      config = "armv7l-unknown-linux-gnueabihf";
      gcc = { cpu = "cortex-a7"; fpu = "neon-vfpv4"; float-abi = "hard"; };
    };
    overlays = [
      (import ./packages/sdl)
    ];
    # snes9x, MAME, FBA/FBNeo, PicoDrive and others are unfreeRedistributable
    config.allowUnfreePredicate = pkg: builtins.substring 0 9 (pkg.pname or "") == "libretro-";
  };

  resolvedOnionSrc = if onionSrc != null then onionSrc else nativePkgs.fetchFromGitHub {
    owner = "MattCatz";
    repo  = "Onion";
    rev   = "3cdfc88407c23687b858a384e16853157bce4dda";
    hash  = "sha256-5bicZN1N2k/zGwgTyyNNF5JremHaEqBSV3dD8q+VFqI=";
  };

  libmi = crossPkgs.libmi;   # from packages/sdl, shared with sdl3's video driver
  chutneyDrmHeaders = crossPkgs.chutneyDrmHeaders;   # from packages/sdl, shared with sdl3's video driver
  lvgl = crossPkgs.callPackage ./packages/lvgl { inherit chutneyDrmHeaders; };
  inherit (crossPkgs.callPackage ./packages/retroarch { }) retroarch cores;   # Plus
  retroarchMini = crossPkgs.callPackage ./packages/retroarch/retroarch.nix { miyoo354 = false; };
  libgamename = crossPkgs.callPackage ./onion/libgamename.nix { onionSrc = resolvedOnionSrc; };
  miyooBlobs = crossPkgs.callPackage ./onion/miyoo-blobs {
    inherit libmi; onionSrc = resolvedOnionSrc;
  };
  onion = crossPkgs.callPackage ./onion {
    inherit libmi searchFilterSrc; onionSrc = resolvedOnionSrc; deps = onionDeps;
  };
  osd = crossPkgs.callPackage ./packages/osd { inherit lvgl onion; deps = onionDeps; };
  # miyoo64's native N64 ports, built from your ROMs (packages/miyoo64)
  miyoo64 = crossPkgs.callPackage ./packages/miyoo64 { };
  charging = crossPkgs.callPackage ./packages/charging { inherit lvgl; };
  covers = crossPkgs.callPackage ./packages/covers { inherit lvgl onion; deps = onionDeps; };
  draining = crossPkgs.callPackage ./packages/draining { inherit lvgl; };
  osdWrapped = nativePkgs.runCommand "osd-wrapped" {} (''
    mkdir -p $out/bin
  '' + wrapStore "osd" "${osd}/libexec/osd/osd" ./onion/store-wrapper.sh);
  # Onion's third-party/SearchFilter submodule (the Onion fetch has no
  # submodules), at the commit Onion pins
  searchFilterSrc = nativePkgs.fetchFromGitHub {
    owner = "OnionUI";
    repo = "SearchFilter";
    rev = "fc95ef8a3e67b54046fd03228df5b922f7bde834";
    fetchSubmodules = true;
    hash = "sha256-oKO4yMVYRq5mx/Uebfp/FYYd5/SsdOMegsqKGU0n7f0=";
  };
  searchFilter = crossPkgs.callPackage ./onion/searchfilter { src = searchFilterSrc; };
  achivmentsd = crossPkgs.callPackage ./packages/achivmentsd {
    src = nativePkgs.lib.cleanSourceWith {
      src = nativePkgs.lib.cleanSource achdSrc;
      filter = path: type: !(type == "directory" && nativePkgs.lib.hasPrefix "build" (baseNameOf path));
    };
  };

  # Store programs get a wrapper that drops Miyoo's LD_LIBRARY_PATH (see
  # onion/store-wrapper.sh) and keeps the program's own name for pgrep.
  wrapStore = name: exe: template: ''
    substitute ${template} $out/bin/${name} --subst-var-by exe ${exe}
    chmod 755 $out/bin/${name}
  '';

  # RetroArch as `retroarch`, the process name keymon
  # looks for when it decides a game is running.
  # The cores and the .info files RetroArch pairs with them by name, which
  # the wrapper's appended config names by store path
  retroarchCores = nativePkgs.buildEnv {
    name = "retroarch-cores";
    paths = [ crossPkgs.libretro-core-info ] ++ builtins.attrValues cores;
  };
  retroarchPlus = nativePkgs.runCommand "retroarch-plus" {} ''
    mkdir -p $out/bin $out/libexec/retroarch $out/share/retroarch
    ln -s ${retroarch}/bin/retroarch $out/libexec/retroarch/retroarch
    substitute ${./onion/retroarch.cfg} $out/share/retroarch/chutney.cfg --subst-var-by cores ${retroarchCores}
    substitute ${./onion/retroarch-wrapper.sh} $out/bin/retroarch \
      --subst-var-by exe $out/libexec/retroarch/retroarch \
      --subst-var-by cfg $out/share/retroarch/chutney.cfg
    chmod 755 $out/bin/retroarch
  '';

  # Programs Onion's scripts call that nixpkgs builds, and jsonval (onion/jsonval.sh)
  # over jq in place of the firmware's. dropbear keeps its host keys where
  # dropbear keeps its host keys on the card: the rootfs is read-only.
  # OpenSSH's scp speaks SFTP unless given -O, so dropbear gets OpenSSH's
  # sftp-server alongside its own scp. Only sftp-server is kept: the rest of
  # OpenSSH's closure is ~50 MiB, and the binary's built-in PATH names
  # OpenSSH's bin, so that reference is struck out.
  openssh = crossPkgs.openssh.override {
    withFIDO = false; withSecurityKey = false; withPAM = false; withLdns = false;
  };
  sftpServer = nativePkgs.runCommand "sftp-server" { nativeBuildInputs = [ nativePkgs.removeReferencesTo ]; } ''
    install -Dm755 ${openssh}/libexec/sftp-server $out/libexec/sftp-server
    remove-references-to -t ${openssh} $out/libexec/sftp-server
  '';
  dropbear = (crossPkgs.dropbear.override {
    enableSCP = true;
    sftpPath = "${sftpServer}/libexec/sftp-server";
  }).overrideAttrs (o: {
    postPatch = (o.postPatch or "") + ''
      for k in dss rsa ecdsa ed25519; do
        K=$(echo $k | tr a-z A-Z)
        echo "#define ''${K}_PRIV_FILENAME \"/mnt/SDCARD/.tmp_update/etc/dropbear/dropbear_''${k}_host_key\"" >> localoptions.h
      done
    '';
  });
  tools = with crossPkgs; [
    [ dropbear "dropbear" ]
    [ dropbear "scp" ]
    [ (lib.getBin jq) "jq" ]
    [ (lib.getBin sqlite) "sqlite3" ]
    [ iw "iw" ]
    [ p7zip "7z" ]
  ];
  storeTools = nativePkgs.runCommand "store-tools" {} (''
    mkdir -p $out/bin
    substitute ${./onion/jsonval.sh} $out/bin/jsonval --subst-var-by jq $out/bin/jq
    chmod 755 $out/bin/jsonval
  '' + nativePkgs.lib.concatMapStrings (t:
    wrapStore (builtins.elemAt t 1) "${builtins.elemAt t 0}/bin/${builtins.elemAt t 1}" ./onion/store-wrapper.sh) tools);

  # Everything Onion's code calls that is not Onion, as one tree its paths
  # are pinned to (onion/pin.py).
  onionDeps = nativePkgs.buildEnv {
    name = "onion-deps";
    paths = [ retroarchPlus retroarchCores miyooBlobs libgamename searchFilter storeTools draining
              (nativePkgs.lib.lowPrio storeBusybox) ];
  };

  # What /nix/profile points at on the unit. Only what outlives a store
  # generation goes through it: the rootfs's switch to the store's s6-rc
  # database (storeServices), the card's bootstrap and launcher shims, ssh
  # sessions.
  profile = nativePkgs.buildEnv {
    name = "onion-profile";
    paths = [ onion osdWrapped (nativePkgs.lib.lowPrio onionDeps) storeServices nix (if mk64Debug then miyoo64.mario-kart-64-dbg else miyoo64.mario-kart-64) ];
  };
  # Nix from ssh sessions: measuring it on the unit.
  nix = crossPkgs.callPackage ./packages/nix {};
  storeServices = crossPkgs.callPackage ./onion/services {
    inherit miyooBlobs onion charging achivmentsd chutneySnd covers lighttpd; osd = osdWrapped; deps = onionDeps; busybox = storeBusybox;
  };
  lighttpd = crossPkgs.lighttpd.override { enableWebDAV = true; };
  # Busybox's halt, poweroff and reboot signal PID 1 as busybox init reads
  # them; the rootfs's s6-svscan does not.
  # inotifyd: network-watch (onion/services) follows system.json with it.
  storeBusybox = crossPkgs.busybox.override {
    extraConfig = ''
      CONFIG_HALT n
      CONFIG_POWEROFF n
      CONFIG_REBOOT n
      CONFIG_INOTIFYD y
    '';
  };

  # Closure of everything above, as the hook on the unit unpacks it.
  tarball = crossPkgs.stdenv.mkDerivation {
    name = "chutney-seed";
    nativeBuildInputs = [
      nativePkgs.gnutar
      nativePkgs.gzip
    ];

    closure = nativePkgs.closureInfo {
      rootPaths = [ profile ];
    };

    buildCommand = ''
      mkdir -p $out
      tar czf $out/outputs.tar.gz -T $closure/store-paths
      sha256sum $out/outputs.tar.gz | cut -d' ' -f1 | tr -d '\n' > $out/outputs.sha256
      echo -n ${profile} > $out/profile
      cp $closure/store-paths $out/store-paths
      cp $closure/registration $out/registration
    '';
  };

  kernel = nativePkgs.callPackage ./device/kernel {};
  fwimg = nativePkgs.callPackage ./device/fwimg { inherit kernel; };
  # Also flashes the rootfs, /config (miservice) and the boot logo; not in
  # `all` until units boot it (TODO.md).
  fwimgRootfs = fwimg.override { inherit rootfs miservice logo; };
  miservice = nativePkgs.callPackage ./device/miyoo-blobs { inherit kernel; };
  logo = nativePkgs.callPackage ./device/logo {};
  device = crossPkgs.pkgsStatic.callPackage ./device/bootstrap {};
  perf = crossPkgs.pkgsStatic.callPackage ./packages/perf { linuxSrc = nativePkgs.linux_6_12; };   # not in the profile
  strace = crossPkgs.pkgsStatic.callPackage ./packages/strace { };   # not in the profile
  mhal = nativePkgs.callPackage ./device/mhal {};
  chutneyDrm = nativePkgs.callPackage ./device/chutney-drm { inherit kernel mhal; };
  # the line out as ALSA card 0, on mhal's audio calls, in place of mi_ao
  # and mi_alsa; load-modules (onion/services) loads it
  chutneySnd = nativePkgs.callPackage ./device/chutney-snd { inherit kernel; };

  # The repacked rootfs (s6 init) and a QEMU vexpress-a15 that boots it:
  # nix-build -A qemu.run && result/bin/chutney-qemu
  rootfs = crossPkgs.pkgsMusl.callPackage ./device/rootfs { kms = chutneyDrm; inherit logo; };

  # The SSD202D machine (QEMU.md): the unit's own kernel on modelled hardware.
  # nix-build -A qemu.ssd202d.run && result/bin/chutney-ssd202d
  ssd202d = rec {
    qemu = nativePkgs.callPackage ./qemu/ssd202d {};
    run = nativePkgs.callPackage ./qemu/ssd202d/run.nix { qemu-ssd202d = qemu; inherit kernel; };
  };
  qemu = rec {
    inherit ssd202d;
    rootfs = crossPkgs.pkgsMusl.callPackage ./device/rootfs { console = "ttyAMA0"; };
    profile = crossPkgs.callPackage ./qemu/store.nix { console = "ttyAMA0"; };
    kernel = nativePkgs.callPackage ./qemu/kernel.nix {};
    card = nativePkgs.callPackage ./qemu/card.nix { inherit profile; };
    run = nativePkgs.callPackage ./qemu/run.nix { inherit kernel rootfs card; };
  };

  all = nativePkgs.symlinkJoin {
    name = "chutney";
    paths = [ tarball fwimg device ];
  };
  # `all` flashing the rootfs and the logo as well (fwimgRootfs), for seed.sh
  allRootfs = nativePkgs.symlinkJoin {
    name = "chutney";
    paths = [ tarball fwimgRootfs device ];
  };
in
{
  inherit tarball profile kernel fwimg fwimgRootfs miservice logo device all allRootfs onionDeps libgamename searchFilter cores miyooBlobs storeTools retroarch retroarchMini retroarchPlus onion perf strace chutneyDrm chutneySnd mhal nix rootfs qemu storeServices;
  inherit lvgl osd charging draining miyoo64 achivmentsd covers;
  bootstrapGui = crossPkgs.callPackage ./packages/bootstrap-gui { inherit lvgl; };
  sdl3 = crossPkgs.sdl3;
  fbtest = crossPkgs.callPackage ./tests/fbtest.nix {};
  disptest = crossPkgs.callPackage ./tests/disptest.nix { inherit libmi; };
  gfxscaletest = crossPkgs.callPackage ./tests/gfxscaletest.nix { inherit libmi; };
  genearest = import ./tests/genearest.nix { inherit kernel; };
  pagecheck = crossPkgs.callPackage ./tests/pagecheck.nix {};
  lvgltest = crossPkgs.callPackage ./tests/lvgltest.nix { inherit lvgl; };
  overlaytest = crossPkgs.callPackage ./tests/overlaytest.nix { inherit lvgl; };
  lottietest = crossPkgs.callPackage ./tests/lottietest.nix { inherit lvgl; };
}
