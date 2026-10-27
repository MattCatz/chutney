#!/bin/sh
# Applies the card's seed (nix-seed/ on its FAT) to its store, mounted on
# /mnt/store, before mount-store puts the overlay up (store/ is its upper
# layer, written directly only while no overlay is): deletes the card's
# store, unpacks the seed's paths and points profile at the seed's. The old
# store goes first because the two need not fit the partition together (1
# GiB; a seed changing a header shared by the cores adds 350 MB). The rootfs's
# own paths are the overlay's lower layer and never on the card unless a seed
# carries them. .seeded holds the applied outputs.sha256, as with the card
# bootstrap's startup-nix.sh, so a store seeded by either is recognised.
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
for f in outputs.tar.gz outputs.sha256 store-paths profile; do
  [ -f $N/$f ] || exit 0
done
read -r want < $N/outputs.sha256
have=
[ -f $C/.seeded ] && read -r have < $C/.seeded
[ "$want" = "$have" ] && exit 0

mount -o remount,rw $F && mkdir -p ${L%/*}
log "=== seed $want over ${have:-nothing}"
rm -rf $C/store $C/profile $C/.seeded $C/tmp
log "old store deleted"
mkdir -p $C/tmp $C/store || { log "mkdir failed"; exit 1; }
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
[ "$(readlink $C/profile)" = "$prof" ] || ln -sfn "$prof" $C/profile 2>> $L || { log "profile link failed"; exit 1; }
log "profile $prof"

rm -rf $C/tmp
sync
printf %s "$want" > $C/.seeded
sync
log "seeded"
