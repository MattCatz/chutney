{ lib
, stdenv
, runCommand
, buildPackages
, callPackage
, busybox
, execline
, s6
, s6-rc
, s6-linux-init
, mdevd
, console ? "ttyS0"
, kms ? null
, fs ? null
, logo ? null
}:

# The rootfs's /nix/store is the lower store of the card's Nix: a card program
# built from the same pkgsMusl uses the rootfs's copy of a path, musl's libc.so
# above all, so every path is kept whole.
# the display's (kms, device/chutney-drm) and the card's (fs) sit in
# /lib/modules and load before the store; the rest are on the miservice
let
  db = callPackage ./services.nix { inherit console kms fs; };

  # /bin/sh is also the shell of Onion's scripts ([[ ]], source, getopts,
  # printf, echo -n: without FANCY_ECHO it prints "-n" and Onion's device
  # model reads as garbage); their other applets come from the store's
  # busybox on PATH.
  busyboxMinimal = busybox.override {
    enableMinimal = true;
    extraConfig = ''
      CONFIG_ASH y
      CONFIG_SH_IS_ASH y
      CONFIG_BASH_IS_NONE y
      CONFIG_ASH_ECHO y
      CONFIG_FEATURE_FANCY_ECHO y
      CONFIG_ASH_TEST y
      CONFIG_ASH_PRINTF y
      CONFIG_ASH_GETOPTS y
      CONFIG_ASH_CMDCMD y
      CONFIG_ASH_BASH_COMPAT y
      CONFIG_ASH_JOB_CONTROL y
      CONFIG_FEATURE_SH_MATH y
      CONFIG_FEATURE_EDITING y
      CONFIG_FEATURE_EDITING_MAX_LEN 1024
      CONFIG_FEATURE_EDITING_VI n
      CONFIG_FEATURE_EDITING_HISTORY 64
      CONFIG_FEATURE_EDITING_SAVEHISTORY n
      CONFIG_FEATURE_REVERSE_SEARCH n
      CONFIG_FEATURE_TAB_COMPLETION y
      CONFIG_FEATURE_USERNAME_COMPLETION n
      CONFIG_FEATURE_EDITING_FANCY_PROMPT n
      CONFIG_FEATURE_EDITING_WINCH y
      CONFIG_FEATURE_EDITING_ASK_TERMINAL n
      CONFIG_MKDIR y
      CONFIG_MOUNT y
      CONFIG_UMOUNT y
      CONFIG_SWAPOFF y
      CONFIG_MV y
      CONFIG_RM y
      CONFIG_SYNC y
      CONFIG_LN y
      CONFIG_GREP y
      CONFIG_TAR y
      CONFIG_FEATURE_TAR_FROM y
      CONFIG_FEATURE_TAR_GNU_EXTENSIONS y
      CONFIG_FEATURE_SEAMLESS_GZ y
      CONFIG_FEATURE_MOUNT_FLAGS y
      CONFIG_READLINK y
      CONFIG_INSMOD y
      CONFIG_FEATURE_READLINK_FOLLOW y
    '';
  };

  programs = map lib.getBin [ busyboxMinimal execline s6 s6-rc s6-linux-init mdevd ];
  # The lower layer of the /nix/store overlay (services.nix, mount-store).
  rootPaths = programs ++ [ db ];
  closure = buildPackages.closureInfo { inherit rootPaths; };

  # The Nix sandbox refuses set-id mode bits; the catch-all logger's directory
  # gets its setgid bit back through a mksquashfs pseudo definition.
  maker = buildPackages.s6-linux-init.overrideAttrs (o: {
    postPatch = (o.postPatch or "") + ''
      substituteInPlace src/init/s6-linux-init-maker.c \
        --replace-fail '"run-image/" UNCAUGHT_DIR, uid, gid, 02750' '"run-image/" UNCAUGHT_DIR, uid, gid, 0750'
    '';
  });
in
runCommand "chutney-rootfs"
{
  nativeBuildInputs = [ buildPackages.squashfsTools buildPackages.openssl maker stdenv.cc.bintools
    buildPackages.nix buildPackages.sqlite ];
  passthru = { inherit rootPaths db; };
} ''
  R=$PWD/root
  mkdir -p $R/nix/store $R/nix/.rootfs $R/bin $R/sbin $R/etc/s6-rc $R/etc/s6-linux-init $R/proc $R/sys $R/dev $R/run \
    $R/tmp $R/var $R/root $R/mnt/SDCARD $R/mnt/store $R/config $R/customer $R/appconfigs

  while read -r p; do
    d=$R$p; mkdir -p $d
    if [ "$p" = ${db} ]; then cp -a $p/. $d/; continue; fi
    [ -d $p/bin ] && cp -a $p/bin $d/
    [ -d $p/libexec ] && cp -a $p/libexec $d/
    if [ -d $p/lib ]; then
      mkdir -p $d/lib
      find $p/lib -maxdepth 1 -name '*.so*' -exec cp -a {} $d/lib/ \;
    fi
  done < ${closure}/store-paths
  chmod -R u+w $R/nix/store
  find $R/nix/store -type f | while read -r f; do
    isELF "$f" && ${stdenv.cc.targetPrefix}strip --strip-unneeded "$f" 2>/dev/null || true
  done

  for p in ${toString programs}; do
    for f in $p/bin/*; do ln -sfn $f $R/bin/$(basename $f); done
  done

  # rc.init loads the display's modules before any service exists: the
  # panel comes up whatever the card and its services do.
  cp -r ${./skel} skel
  chmod -R u+w skel
  ${lib.optionalString (kms != null) ''
    sed -i 's|^if { s6-rc-init|foreground { /bin/sh -c "for m in ${toString kms.loadOrder}; do insmod /lib/modules/${kms.version}/\$m.ko \|\| break; done" }\n&|' skel/rc.init
    grep -q insmod skel/rc.init
  ''}
  s6-linux-init-maker -c /etc/s6-linux-init/current -p /nix/profile/bin:/bin -m 0022 -1 -D default \
    -f skel $R/etc/s6-linux-init/current
  ln -s /etc/s6-linux-init/current/bin/init $R/sbin/init
  ln -s /etc/s6-linux-init/current/bin/init $R/linuxrc   # the unit's bootargs say init=/linuxrc
  ln -s ${db} $R/etc/s6-rc/compiled
  ln -s /mnt/store/profile $R/nix/profile   # the card's Nix profile (store-seed)
  cp ${./mdev.conf} $R/etc/mdev.conf
  install -D -m 755 ${./input-link.sh} $R/etc/mdev/input-link
  ${lib.optionalString (kms != null) ''
    mkdir -p $R/lib/modules/${kms.version}
    cp ${kms}/modules/${kms.version}/*.ko $R/lib/modules/${kms.version}/
  ''}
  ${lib.optionalString (fs != null) ''
    mkdir -p $R/lib/modules/${fs.version}
    cp ${fs}/modules/${fs.version}/*.ko $R/lib/modules/${fs.version}/
  ''}
  ${lib.optionalString (logo != null) ''
    mkdir -p $R/lib/firmware
    cp ${logo}/logo.argb $R/lib/firmware/chutney-logo.argb
  ''}
  echo "root:$(openssl passwd -6 -salt chutney chutney):0:0:root:/root:/bin/sh" > $R/etc/passwd   # fixed salt: reproducible
  echo 'root:x:0:' > $R/etc/group
  # Written by the network scripts.
  ln -s /appconfigs/resolv.conf $R/etc/resolv.conf
  ln -s /appconfigs/nsswitch.conf $R/etc/nsswitch.conf

  # NAR hash and size are taken after the strip, so a check of a path's
  # contents agrees. --register-validity would read and chown each path by its
  # /nix/store name, the sandbox's own store. The unit opens the database
  # read-only: no WAL, no lock files. Nix 2.28 creates its state directories
  # and the store's .links as it opens any store, and only skips the ones that
  # exist: those made here stay.
  export HOME=$TMPDIR NIX_CONF_DIR=$TMPDIR NIX_STATE_DIR=$TMPDIR/nix-state NIX_LOG_DIR=$TMPDIR/nix-log
  printf 'build-users-group =\nsandbox = false\n' > $NIX_CONF_DIR/nix.conf
  while read -r p; do
    read -r _; read -r _; read -r _; read -r n
    echo $p
    echo "sha256:$(nix-hash --type sha256 --base32 $R$p < /dev/null)"
    nix-store --dump $R$p < /dev/null | wc -c
    echo
    echo $n
    for ((j = 0; j < n; j++)); do read -r r; echo $r; done
  done < ${closure}/registration > registration
  V=$R/nix/var/rootfs
  nix-store --store "local?real=$R/nix/store&state=$V" --load-db < registration
  sqlite3 $V/db/db.sqlite 'pragma journal_mode = delete' > /dev/null
  rm -f $V/db/big-lock $V/db/reserved
  ln -sfn /nix/var/rootfs/profiles $V/gcroots/profiles   # it points into the build directory

  mkdir -p $out
  mksquashfs $R $out/rootfs.squashfs -comp zstd -Xcompression-level 19 -b 131072 -all-root -noappend -quiet \
    -p 'etc/s6-linux-init/current/run-image/uncaught-logs m 2750 0 0'
''
