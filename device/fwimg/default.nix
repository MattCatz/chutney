{ lib
, runCommand
, python3
, kernel
, rootfs ? null
, miservice ? null
, logo ? null
, baseDate ? "20261029"
}:

# The stock U-Boot flashes this on a cold boot with USB power whenever `build:`
# differs from env `miyoo_version` (plain strcmp). Onion reads the version as a
# 12-digit number in places, so it is baseDate plus four digits of the payloads' hash.
# `chutney.fw=<id>` in the bootargs names the flashed firmware in /proc/cmdline.
let
  payloads = [ "${kernel}/uImage.xz" ] ++ lib.optional (rootfs != null) "${rootfs}/rootfs.squashfs"
    ++ lib.optional (miservice != null) "${miservice}/miservice.squashfs"
    ++ lib.optional (logo != null) "${logo}/logo.img";
in
runCommand "miyoo354_fw.img" { nativeBuildInputs = [ python3 ]; } ''
  mkdir -p $out
  hash=$(cat ${toString payloads} | sha256sum | cut -d' ' -f1)
  digits=$(echo $hash | tr -dc 0-9)0000
  ver=${baseDate}''${digits:0:4}
  id=''${hash:0:16}
  python3 ${./mkfwimg.py} $ver $id $out/miyoo354_fw.img KERNEL=${kernel}/uImage.xz \
    ${lib.optionalString (rootfs != null) "rootfs=${rootfs}/rootfs.squashfs"} \
    ${lib.optionalString (miservice != null) "miservice=${miservice}/miservice.squashfs"} \
    ${lib.optionalString (logo != null) "LOGO=${logo}/logo.img"}
  echo -n $ver > $out/version
  echo $id > $out/id
''
