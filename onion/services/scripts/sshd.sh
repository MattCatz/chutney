# root's password is the rootfs's (chutney), refused once ssh-keys has
# installed a key from the card.
mkdir -p /mnt/SDCARD/.tmp_update/etc/dropbear
keys=/var/lib/dropbear
[ -s $keys/authorized_keys ] && exec dropbear -F -E -R -s -D $keys
exec dropbear -F -E -R
