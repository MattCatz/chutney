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
# programs live in a /nix/store of their own (shared glibc), reached through
# /bin. Everything else comes from the SD store once mount-store is up, except the
# display: its KMS modules (kms, device/chutney-drm) and mhal.ko sit in
# /lib/modules and load before the store (services.nix, display).
let
  db = callPackage ./services.nix { inherit console; display = kms != null; };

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
  nativeBuildInputs = [ buildPackages.squashfsTools buildPackages.openssl maker stdenv.cc.bintools ];
  passthru = { inherit rootPaths db; };
} ''
  R=$PWD/root
  mkdir -p $R/nix/store $R/bin $R/sbin $R/etc/s6-rc $R/etc/s6-linux-init $R/proc $R/sys $R/dev $R/run \
    $R/tmp $R/var $R/root $R/mnt/SDCARD $R/mnt/store $R/config $R/customer $R/appconfigs

  # Runtime parts only: programs and shared libraries, no archives, headers
  # or glibc's locales and tools.
  while read -r p; do
    d=$R$p; mkdir -p $d
    if [ "$p" = ${db} ]; then cp -a $p/. $d/; continue; fi
    [ -d $p/bin ] && [ "''${p#*-glibc-}" = "$p" ] && cp -a $p/bin $d/
    [ -d $p/libexec ] && [ "''${p#*-glibc-}" = "$p" ] && cp -a $p/libexec $d/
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

  s6-linux-init-maker -c /etc/s6-linux-init/current -p /nix/profile/bin:/bin -m 0022 -1 -D default \
    -f ${./skel} $R/etc/s6-linux-init/current
  ln -s /etc/s6-linux-init/current/bin/init $R/sbin/init
  ln -s /etc/s6-linux-init/current/bin/init $R/linuxrc   # the unit's bootargs say init=/linuxrc
  ln -s ${db} $R/etc/s6-rc/compiled
  ln -s /mnt/store/profile $R/nix/profile   # the card's, set by store-seed
  cp ${./mdev.conf} $R/etc/mdev.conf
  ${lib.optionalString (kms != null) ''
    mkdir -p $R/lib/modules/4.9.84
    cp ${kms}/modules/4.9.84/*.ko $R/lib/modules/4.9.84/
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

  # Keep only what boot can reach, starting from the files outside the store
  # and the database: absolute store paths to programs, names of /bin
  # programs in non-ELF files, ELF interpreters and NEEDED libraries. A
  # program run only through dlopen() or a name built at run time is missed;
  # nothing on the rootfs does either today.
  declare -A keep
  queue=()
  add() { [ -n "''${keep[$1]:-}" ] || { keep[$1]=1; queue+=("$1"); }; }
  while read -r f; do add "$f"; done < <(find $R -path $R/nix -prune -o -type f -print; find $R${db} -type f)
  while [ ''${#queue[@]} -gt 0 ]; do
    f=''${queue[0]}; queue=("''${queue[@]:1}")
    if [ -L "$f" ]; then
      t=$(readlink "$f")
      case $t in /*) add "$R$t" ;; *) add "$(dirname "$f")/$t" ;; esac
      continue
    fi
    for p in $(grep -aoE '/nix/store/[a-z0-9]{32}-[^/[:space:]"]+/(bin|libexec)/[A-Za-z0-9_.+-]+' "$f" | sort -u); do
      if [ -e "$R$p" ] || [ -L "$R$p" ]; then add "$R$p"; fi
    done
    if isELF "$f"; then
      interp=$(${stdenv.cc.targetPrefix}readelf -l "$f" | sed -n 's/.*interpreter: \(.*\)]/\1/p')
      [ -z "$interp" ] || add "$R$interp"
      dyn=$(${stdenv.cc.targetPrefix}readelf -d "$f")
      rpath=$(echo "$dyn" | sed -n 's/.*R.*PATH.*\[\(.*\)\]/\1/p' | tr : ' ')
      for so in $(echo "$dyn" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
        hit=
        for d in $rpath $R/nix/store/*-glibc-*/lib; do
          case $d in $R/*) ;; *) d=$R$d ;; esac
          if [ -e "$d/$so" ] || [ -L "$d/$so" ]; then hit=$d/$so; break; fi
        done
        [ -n "$hit" ] || { echo "rootfs: $f needs $so, not found" >&2; exit 1; }
        add "$hit"
      done
    else
      for w in $(tr -c 'A-Za-z0-9_.+-' '\n' < "$f" | sort -u); do
        if [ -L "$R/bin/$w" ]; then add "$R/bin/$w"; fi
      done
    fi
  done
  find $R/nix/store -mindepth 2 \( -type f -o -type l \) -not -path "$R${db}/*" | while read -r f; do
    [ -n "''${keep[$f]:-}" ] || rm "$f"
  done
  find $R/nix/store -mindepth 1 -depth -type d -empty -delete
  for l in $R/bin/*; do [ -n "''${keep[$l]:-}" ] || rm "$l"; done

  mkdir -p $out
  mksquashfs $R $out/rootfs.squashfs -comp zstd -Xcompression-level 19 -b 131072 -all-root -noappend -quiet \
    -p 'etc/s6-linux-init/current/run-image/uncaught-logs m 2750 0 0'
''
