# chutney-switch PROFILE: PROFILE becomes /nix/profile's next generation and
# s6-rc moves onto its database, restarting each service whose line in
# compiled/hashes changed. A live database without hashes restarts nothing.
#
# A PROFILE built for other firmware than the flashed one is only staged:
# profiles/pending names its generation, its miyoo354_fw.img goes on the FAT
# for U-Boot, and store-switch (rootfs) makes it current at the first boot
# that runs its firmware. Switching to a profile that runs here cancels it.
#
# Restarting wifi can drop the ssh session running this, and s6-rc-update
# must not be interrupted: hangups are ignored (s6-rc-update inherits that)
# and the output goes to /run/chutney-switch.log, which the session follows
# while it lasts.
set -e
db=$(readlink -f "$1/etc/s6-rc/compiled")
[ -f "$db/hashes" ] || { echo "usage: chutney-switch /nix/store/...-onion-profile" >&2; exit 2; }

profiles=/mnt/store/var/nix/profiles
# past every generation, a staged one too
n=0
for l in $profiles/default-*-link; do
    k=${l##*/default-}; k=${k%-link}
    [ -L "$l" ] && [ "$k" -gt $n ] && n=$k
done
gen=default-$((n + 1))-link

fw=$1/share/chutney/firmware
want=
[ -f $fw/id ] && read -r want < $fw/id
have=$(sed -n 's/.*chutney\.fw=\([^ ]*\).*/\1/p' /proc/cmdline)
if [ -n "$want" ] && [ "$want" != "$have" ]; then
    cp $fw/miyoo354_fw.img /mnt/SDCARD/miyoo354_fw.img.new
    mv /mnt/SDCARD/miyoo354_fw.img.new /mnt/SDCARD/miyoo354_fw.img
    ln -s "$1" $profiles/$gen
    ln -s $gen $profiles/pending.new
    mv -T $profiles/pending.new $profiles/pending
    sync
    echo "$gen: $1"
    echo "staged: it runs on firmware $want, this unit has ${have:-none}."
    echo "Power off, then power on with USB power connected: U-Boot flashes it."
    exit 0
fi

log=/run/chutney-switch.log
: > $log
tail -f $log &
trap "sleep 1; kill $!" EXIT
trap '' HUP PIPE
exec < /dev/null >> $log 2>&1

ln -s "$1" $profiles/$gen
ln -s $gen $profiles/default.new
mv -T $profiles/default.new $profiles/default
if [ -L $profiles/pending ]; then
    echo "staged $(readlink $profiles/pending) cancelled"
    rm -f $profiles/pending /mnt/SDCARD/miyoo354_fw.img
fi
sync
echo "$gen: $1"

conv=/run/chutney-switch.conv
old=/run/s6-rc/compiled/hashes
if [ -f $old ]; then
    awk 'NR == FNR { new[$1] = $2; next } $1 in new && new[$1] != $2 { print $1, "restart" }' "$db/hashes" $old
fi > $conv
sed 's/^/  /' $conv
# s6-rc-update ends in s6-rc -X, holding no lock (s6rc_lock's fd is
# close-on-exec), and network-watch runs s6-rc -b when it starts and when
# system.json is written: two s6-rc writing state at once kill one. Down
# through the update, it comes back under the lock below.
s6-rc -b -d change network-watch
s6-rc-update -f $conv "$db"
# booted into firmware-pending: its screen holds the display covers needs
s6-rc -d change pot-pending
s6-rc -u change default
