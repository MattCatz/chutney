# CRs are stripped: a key saved on Windows otherwise never matches. sshd.sh turns password logins off when the copy is there;
# removing the card's file brings them back on the next boot.
src=/mnt/SDCARD/.tmp_update/etc/dropbear/authorized_keys
dst=/var/lib/dropbear/authorized_keys
rm -f $dst
if grep -q '^[^#]' $src 2> /dev/null; then
    mkdir -p -m 700 ${dst%/*}
    tr -d '\r' < $src > $dst
    chmod 600 $dst
fi
exit 0
