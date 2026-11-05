#!/bin/sh
# Applies the card's seed to its store before mount-store puts the overlay up:
# store/ is written directly only while no overlay is. The old store goes first
# because the two need not fit the partition together. .seeded is written
# last, so the next boot repeats an interrupted run; it holds outputs.sha256,
# as startup-nix.sh's does, so a store seeded by either is recognised.
#
# The rootfs busybox has no df, wc or awk: the shell does the counting.
C=/mnt/store
F=/run/seed-fat
N=$F/nix-seed
L=$F/.tmp_update/logs/chutney/store-seed.log

log() { read -r up _ < /proc/uptime; echo "$up $*" >> $L; sync; }

finish() {
  rc=$?
  [ -w $L ] && log "exit $rc"
  umount $F
}

mkdir -p $F
mount -t vfat -o ro /dev/mmcblk0p1 $F || exit 0
trap finish EXIT
for f in outputs.tar.gz outputs.sha256 store-paths profile registration; do
  [ -f $N/$f ] || exit 0
done
read -r want < $N/outputs.sha256
have=
[ -f $C/.seeded ] && read -r have < $C/.seeded
[ "$want" = "$have" ] && exit 0

mount -o remount,rw $F && mkdir -p ${L%/*}
log "=== seed $want over ${have:-nothing}"
rm -rf $C/store $C/var $C/profile $C/.seeded $C/tmp
log "old store deleted"
mkdir -p $C/tmp $C/store $C/var/nix/profiles || { log "mkdir failed"; exit 1; }
n=0
while read -r p; do
  echo "nix/store/${p##*/}"
  n=$((n + 1))
done < $N/store-paths > $C/tmp/members
log "unpacking $n paths"
if [ -s $C/tmp/members ]; then
  (cd $C/tmp && tar -xzf $N/outputs.tar.gz -T members) 2>> $L || { log "tar failed"; exit 1; }
  sync
  log "unpacked"
  for p in $C/tmp/nix/store/*; do
    [ -e "$p" ] || continue
    mv "$p" $C/store/${p##*/} 2>> $L || { log "mv ${p##*/} failed"; exit 1; }
  done
fi

read -r prof < $N/profile
[ -d $C/store/${prof##*/} ] || { log "profile ${prof##*/} not in the seed"; exit 1; }
ln -s "$prof" $C/var/nix/profiles/default-1-link 2>> $L &&
  ln -s default-1-link $C/var/nix/profiles/default 2>> $L &&
  ln -s var/nix/profiles/default $C/profile 2>> $L || { log "profile link failed"; exit 1; }
while IFS= read -r l; do printf '%s\n' "$l"; done < $N/registration > $C/var/nix/seed-registration ||
  { log "registration copy failed"; exit 1; }
log "profile $prof"

rm -rf $C/tmp
sync
printf %s "$want" > $C/.seeded
sync
log "seeded"
