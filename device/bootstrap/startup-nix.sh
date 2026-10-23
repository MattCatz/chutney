#!/bin/sh
# Mount the store partition, unpack a newer seed, then delete every store path
# outside the seed's closure: the profile is the only root.
DEV=/dev/mmcblk0p2
MNT=/mnt/SDCARD/nix
SEED=/mnt/SDCARD/nix-seed
LOG=/mnt/SDCARD/.tmp_update/logs/nix.log
log() { echo "$(date '+%F %T') $*" >> "$LOG"; }

mkdir -p "$MNT" "$(dirname "$LOG")"
if [ ! -b "$DEV" ]; then
  # seed.sh --carve drops the flag; the bootstrap reboots when it has written the table.
  [ -f "$SEED/carve" ] && exec sh "$(dirname "$0")/../bin/bootstrap-carve.sh"
  log "no $DEV"; exit 0
fi
if ! grep -q " $MNT " /proc/mounts; then
  # Formatting on a kernel that cannot mount the result would leave no store.
  grep -qw f2fs /proc/filesystems || { log "kernel has no f2fs"; exit 0; }
  if ! mount -t f2fs -o noatime "$DEV" "$MNT" 2>>"$LOG"; then
    log "mount failed; formatting $DEV"
    "$(dirname "$0")/../bin/mkfs.f2fs" -f -l nix "$DEV" >>"$LOG" 2>&1 || { log "mkfs.f2fs failed"; exit 0; }
    mount -t f2fs -o noatime "$DEV" "$MNT" 2>>"$LOG" || { log "mount failed after mkfs"; exit 0; }
  fi
  log "mounted $DEV ($(df -k "$MNT" | tail -1 | awk '{print $4}') KiB free)"
fi

profile() {  # /nix/profile -> the closure's profile path, once it is in the store
  [ -f "$SEED/profile" ] || return 0
  p=$(cat "$SEED/profile"); [ -d "$MNT/store/${p##*/}" ] || return 0
  [ "$(readlink "$MNT/profile" 2>/dev/null)" = "$p" ] || { ln -sfn "$p" "$MNT/profile" && log "profile -> $p"; }
}

gc() {
  [ -f "$SEED/store-paths" ] && [ -f "$SEED/profile" ] || return 0
  [ "$(readlink "$MNT/profile")" = "$(cat "$SEED/profile")" ] || return 0
  grep -qxF "$(cat "$SEED/profile")" "$SEED/store-paths" || return 0   # list from another build
  n=0
  for p in "$MNT"/store/*; do
    grep -qxF "/nix/store/${p##*/}" "$SEED/store-paths" || { rm -rf "$p" && n=$((n+1)); }
  done
  log "gc: removed $n store paths ($(df -k "$MNT" | tail -1 | awk '{print $4}') KiB free)"
}

[ -f "$SEED/outputs.tar.gz" ] && [ -f "$SEED/outputs.sha256" ] || exit 0
want=$(cat "$SEED/outputs.sha256")
have=$(cat "$MNT/.seeded" 2>/dev/null)
[ "$want" = "$have" ] && { profile; exit 0; }

log "seeding $want"
mkdir -p "$MNT/store" "$MNT/tmp" && cd "$MNT/tmp" || exit 0
rm -rf nix
if tar -xzf "$SEED/outputs.tar.gz"; then
  n=0
  for p in nix/store/*; do
    [ -e "$MNT/store/${p##*/}" ] || { mv "$p" "$MNT/store/" && n=$((n+1)); }
  done
  echo -n "$want" > "$MNT/.seeded"
  log "seeded: $n new store paths"
  profile
  gc
else
  log "seed tarball failed to unpack"
fi
rm -rf nix
sync
