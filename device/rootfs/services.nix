{ lib
, runCommand
, buildPackages
, console ? "ttyS0"   # the unit's UART; QEMU's vexpress has ttyAMA0
, kms ? null
, fs ? null
, extra ? { }         # the store's services: given, this is the store's database;
                      # boot = false keeps one out of default (started on demand);
                      # pending, if given, says whether it is in firmware-pending
}:

# The build machine's s6-rc-compile is nixpkgs-patched to record the target's
# store paths.
let
  seed = runCommand "chutney-store-seed" { } ''
    install -D -m 755 ${./store-seed.sh} $out/bin/store-seed
    install -D -m 755 ${./store-register.sh} $out/bin/store-register
  '';

  services = {
    mount-proc = { type = "oneshot"; up = "mount -t proc proc /proc"; };
    mount-sys = { type = "oneshot"; up = "mount -t sysfs sysfs /sys"; };
    # The writable scratch the read-only rootfs lacks.
    mount-tmp = {
      type = "oneshot";
      up = ''
        if { mount -t tmpfs -o mode=1777,nosuid,nodev tmpfs /tmp }
        if { mount -t tmpfs -o mode=0755,nosuid,nodev tmpfs /var }
        mkdir -p /var/run /var/lock'';
    };
    mount-devpts = {
      type = "oneshot";
      up = ''
        if { mkdir -p /dev/pts /dev/shm }
        mount -t devpts devpts /dev/pts'';
    };

    mdevd = {
      type = "longrun";
      run = "mdevd -D 3";
      notification-fd = 3;
      dependencies = [ "mount-sys" ];
    };
    # No -O: nothing depends on coldplug having been handled (the store is
    # event-started).
    mdevd-coldplug = { type = "oneshot"; up = "mdevd-coldplug"; dependencies = [ "mdevd" ]; };

    # The rootfs's store is bound to /nix/.rootfs so Nix can reach it under the
    # overlay. Nothing may write to /mnt/store/store directly while the
    # overlay is up (overlayfs leaves that undefined), and deleting a rootfs
    # path through /nix/store would leave a whiteout hiding it for good.
    mount-card = {
      type = "oneshot";
      up = "mount -t f2fs -o noatime /dev/mmcblk0p2 /mnt/store";
      dependencies = lib.optional (fs != null) "load-fs";
    };
    # rc.init has it mounted already when the display's modules are there.
    mount-config = { type = "oneshot"; up = "/bin/sh -c \"[ -d /config/lib ] || mount -t squashfs -o ro /dev/mtdblock5 /config\""; };
    store-seed = {
      type = "oneshot";
      up = "${seed}/bin/store-seed";
      dependencies = [ "mount-card" ];
    };
    mount-store = {
      type = "oneshot";
      up = ''
        if { mkdir -p /mnt/store/store /mnt/store/.work }
        if { mount -o bind /nix/store /nix/.rootfs }
        mount -t overlay -o lowerdir=/nix/.rootfs,upperdir=/mnt/store/store,workdir=/mnt/store/.work overlay /nix/store'';
      dependencies = [ "store-seed" ];
    };
    # A new seed's paths into the card's Nix database (store-register.sh).
    store-register = {
      type = "oneshot";
      up = "${seed}/bin/store-register";
      dependencies = [ "mount-store" ];
    };

    # s6-supervise starts it as a session leader, so opening the tty makes it
    # the controlling terminal (job control, ^C); /dev/console cannot be one.
    # An interactive shell ignores SIGTERM: stopped with SIGTERM it never dies,
    # and shutdown waits on it forever.
    console-shell = {
      type = "longrun";
      down-signal = "SIGHUP";
      run = ''
        redirfd -u 0 /dev/${console}
        fdmove -c 1 0
        fdmove -c 2 0
        sh -l'';
    };

  } // lib.optionalAttrs (fs != null) {
    # The filesystems past squashfs, from /lib/modules; those loaded already
    # (a database switch runs this again) are left.
    load-fs = {
      type = "oneshot";
      up = ''
        /bin/sh -c "for m in ${toString fs.loadOrder}; do grep -q \"^''${m//-/_} \" /proc/modules || insmod /lib/modules/${fs.version}/$m.ko || break; done; exit 0"'';
      dependencies = [ "mount-proc" ];
    };
  } // lib.optionalAttrs (kms != null) {
    # The display is up before s6-rc runs: rc.init loads its modules
    # (default.nix), so nothing here can hold it up. What needs the panel
    # depends on this.
    display = { type = "oneshot"; up = "exit 0"; };
  } // {
    # The store's database (mdev.conf switches to it) also holds the store in
    # default, so a later "telinit default" (s6-rc -p) does not unmount it.
    default = {
      type = "bundle";
      contents = base
        ++ lib.optionals (extra != { }) ([ "store" ] ++ lib.attrNames (lib.filterAttrs (_: s: s.boot or true) extra));
    };
    store = { type = "bundle"; contents = [ "mount-store" "store-register" ]; };
  } // lib.optionalAttrs (extra != { }) {
    # What store-switch brings up instead of default while a staged firmware
    # waits for U-Boot: a service's `pending`, else its `boot`.
    firmware-pending = {
      type = "bundle";
      contents = base ++ [ "store" ]
        ++ lib.attrNames (lib.filterAttrs (_: s: s.pending or (s.boot or true)) extra);
    };
  } // lib.mapAttrs (_: s: removeAttrs s [ "boot" "pending" ]) extra;

  base = [ "mount-proc" "mount-sys" "mount-tmp" "mount-devpts" "mdevd" "mdevd-coldplug" "console-shell" ]
    ++ lib.optionals (kms != null) [ "display" ]
    ++ lib.optional (fs != null) "load-fs";   # the SD host's driver: the card's event follows

  write = name: s:
    let
      d = "src/${name}";
      line = file: text: "printf '%s\\n' ${lib.escapeShellArg text} > ${d}/${file}\n";
      entries = dir: lib.concatMapStrings (e: "touch ${d}/${dir}/${e}\n");
    in
    "mkdir -p ${d}/dependencies.d ${d}/contents.d\n"
    + line "type" s.type
    + lib.optionalString (s ? up) (line "up" s.up)
    + lib.optionalString (s ? down) (line "down" s.down)
    + lib.optionalString (s ? run) (line "run" "#!/bin/execlineb -P\n${s.run}" + "chmod 755 ${d}/run\n")
    + lib.optionalString (s ? finish) (line "finish" "#!/bin/execlineb -P\n${s.finish}" + "chmod 755 ${d}/finish\n")
    + lib.optionalString (s ? timeout-finish) (line "timeout-finish" (toString s.timeout-finish))
    + lib.optionalString (s ? notification-fd) (line "notification-fd" (toString s.notification-fd))
    + lib.optionalString (s ? down-signal) (line "down-signal" s.down-signal)
    # an instanced service's template (s6-instance-maker's layout): a
    # service directory each instance gets a copy of
    + lib.optionalString (s ? template) "cp -r ${s.template} ${d}/template\nchmod -R u+w ${d}/template\n"
    + entries "dependencies.d" (s.dependencies or [ ])
    + entries "contents.d" (s.contents or [ ]);
in
runCommand "chutney-s6-rc-db" { nativeBuildInputs = [ buildPackages.s6-rc ]; } (''
  ${lib.concatStrings (lib.mapAttrsToList write services)}
  s6-rc-compile $out src
'' + lib.optionalString (extra != { }) ''
  # hashes: each of extra's services and a hash of its source directory, which
  # chutney-switch (onion/services) compares across databases to pick what
  # s6-rc-update restarts. The rootfs's own are left out: only a new rootfs
  # changes them.
  for n in ${toString (lib.attrNames extra)}; do
    echo "$n $(cd src/$n && find . -type f | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-32)" >> $out/hashes
  done
'')
