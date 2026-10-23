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

mkdir -p $F
mount -t vfat -o ro /dev/mmcblk0p1 $F || exit 0
trap 'umount $F' EXIT
for f in outputs.tar.gz outputs.sha256 store-paths profile; do
  [ -f $N/$f ] || exit 0
done
read -r want < $N/outputs.sha256
have=
[ -f $C/.seeded ] && read -r have < $C/.seeded
[ "$want" = "$have" ] && exit 0

rm -rf $C/store $C/profile $C/.seeded $C/tmp
mkdir -p $C/tmp $C/store || exit 1
while read -r p; do
  echo "nix/store/${p##*/}"
done < $N/store-paths > $C/tmp/members
if [ -s $C/tmp/members ]; then
  (cd $C/tmp && tar -xzf $N/outputs.tar.gz -T members) || exit 1
  sync
  for p in $C/tmp/nix/store/*; do
    [ -e "$p" ] || continue
    mv "$p" $C/store/${p##*/} || exit 1
  done
fi

read -r prof < $N/profile
[ -d $C/store/${prof##*/} ] || exit 1
[ "$(readlink $C/profile)" = "$prof" ] || ln -sfn "$prof" $C/profile || exit 1

rm -rf $C/tmp
sync
printf %s "$want" > $C/.seeded
sync
