{ runCommand
, callPackage
, busybox
, console
, fs
}:

# A stand-in store profile for QEMU.
let
  db = callPackage ../device/rootfs/services.nix {
    inherit console fs;
    extra.store-heartbeat = {
      type = "longrun";
      run = "${busybox}/bin/busybox sleep 2147483647";
      dependencies = [ "mount-store" ];
    };
  };
in
runCommand "chutney-qemu-profile" { } ''
  mkdir -p $out/etc/s6-rc $out/bin
  ln -s ${db} $out/etc/s6-rc/compiled
  ln -s ${busybox}/bin/busybox $out/bin/busybox
''
