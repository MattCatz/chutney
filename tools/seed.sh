#!/usr/bin/env bash
# seed.sh [--carve] [--no-fw] [--no-store] <result-dir> <card>
#   <result-dir>  output of `nix-build -A all` (a symlinkJoin of kernel image,
#                 store tarball and device files)
#   <card>        a local mount of the card's FAT partition, or user@host for
#                 the running unit (files go over scp)
#   --carve       also drop nix-seed/carve: on its next boot the unit carves
#                 the store partition off the end of the card (one reboot)
#   --no-fw       leave miyoo354_fw.img (kernel, and the rootfs when built
#                 in) off the card
#   --no-store    leave the seed and the card bootstrap off the card
# Makes the card's runtime.sh the bootstrap that runs Onion's runtime from
# the store. The unit picks the kernel up on its next cold boot with USB
# power, and the hook unpacks the store on its next boot.
set -euo pipefail
carve=0 fw=1 store=1
while [ $# -gt 0 ]; do
  case $1 in
    --carve) carve=1 ;;
    --no-fw) fw=0 ;;
    --no-store) store=0 ;;
    *) break ;;
  esac
  shift
done
[ $# -eq 2 ] || { echo "usage: $0 [--carve] [--no-fw] [--no-store] <result-dir> <card>" >&2; exit 1; }
[ $carve = 1 ] && [ $store = 0 ] && { echo "--carve needs the store" >&2; exit 1; }
res=$1; card=$2
[ -f "$res/miyoo354_fw.img" ] && [ -f "$res/outputs.tar.gz" ] && [ -x "$res/bin/nsrun" ] || {
  echo "not a chutney result: $res" >&2; exit 1; }

files=()
[ $fw = 1 ] && files+=("miyoo354_fw.img:miyoo354_fw.img:644")
if [ $store = 1 ]; then
  files+=(
    "outputs.tar.gz:nix-seed/outputs.tar.gz:644"
    "outputs.sha256:nix-seed/outputs.sha256:644"
    "startup/nix.sh:.tmp_update/startup/nix.sh:755"
    "bin/nsrun:.tmp_update/bin/nsrun:755"
    "bin/nix-run:.tmp_update/bin/nix-run:755"
    "bin/bootstrap-runtime.sh:.tmp_update/bootstrap-runtime.sh:755"
    "bin/carve:.tmp_update/bin/carve:755"
    "bin/mkfs.f2fs:.tmp_update/bin/mkfs.f2fs:755"
    "bin/bootstrap-carve.sh:.tmp_update/bin/bootstrap-carve.sh:755"
  )
  [ -f "$res/profile" ] && files+=("profile:nix-seed/profile:644")
  [ -f "$res/store-paths" ] && files+=("store-paths:nix-seed/store-paths:644")
  [ -f "$res/registration" ] && files+=("registration:nix-seed/registration:644")
fi
[ ${#files[@]} -gt 0 ] || { echo "nothing to copy" >&2; exit 1; }

if [[ $card == *@* ]]; then
  dirs= modes=
  for f in "${files[@]}"; do IFS=: read -r src dst mode <<<"$f"
    dirs+=" /mnt/SDCARD/$(dirname "$dst")"
    modes+="chmod $mode /mnt/SDCARD/$dst && "
  done
  ssh -o LogLevel=ERROR "$card" "mkdir -p$dirs"
  for f in "${files[@]}"; do IFS=: read -r src dst mode <<<"$f"
    echo "  -> $dst"
    scp -q -o LogLevel=ERROR "$res/$src" "$card:/mnt/SDCARD/$dst"
  done
  post=$modes
  [ $carve = 1 ] && post+="touch /mnt/SDCARD/nix-seed/carve && "
  [ $store = 1 ] && post+="cp /mnt/SDCARD/.tmp_update/bootstrap-runtime.sh /mnt/SDCARD/.tmp_update/runtime.sh && "
  sums=; [ $fw = 1 ] && sums+=" /mnt/SDCARD/miyoo354_fw.img"; [ $store = 1 ] && sums+=" /mnt/SDCARD/nix-seed/outputs.tar.gz"
  ssh -o LogLevel=ERROR "$card" "${post}sync && md5sum$sums"
else
  [ -d "$card/.tmp_update" ] || { echo "$card does not look like an Onion card" >&2; exit 1; }
  for f in "${files[@]}"; do IFS=: read -r src dst mode <<<"$f"
    echo "  -> $dst"
    mkdir -p "$(dirname "$card/$dst")"
    cp "$res/$src" "$card/$dst" && chmod "$mode" "$card/$dst"   # BSD install has no -D
  done
  [ $carve = 1 ] && touch "$card/nix-seed/carve"
  [ $store = 1 ] && cp "$card/.tmp_update/bootstrap-runtime.sh" "$card/.tmp_update/runtime.sh"
  sync
fi
[ $fw = 1 ] && echo "kernel version in image: $(cat "$res/version")"
exit 0
