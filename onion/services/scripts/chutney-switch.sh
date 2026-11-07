# chutney-switch PROFILE: PROFILE becomes /nix/profile's next generation and
# s6-rc moves onto its database, restarting each service whose line in
# compiled/hashes changed. A live database without hashes restarts nothing.
#
# Restarting wifi can drop the ssh session running this, and s6-rc-update
# must not be interrupted: hangups are ignored (s6-rc-update inherits that)
# and the output goes to /run/chutney-switch.log, which the session follows
# while it lasts.
set -e
db=$(readlink -f "$1/etc/s6-rc/compiled")
[ -f "$db/hashes" ] || { echo "usage: chutney-switch /nix/store/...-onion-profile" >&2; exit 2; }

log=/run/chutney-switch.log
: > $log
tail -f $log &
trap "sleep 1; kill $!" EXIT
trap '' HUP PIPE
exec < /dev/null >> $log 2>&1

profiles=/mnt/store/var/nix/profiles
n=$(readlink $profiles/default); n=${n#default-}; n=${n%-link}
gen=default-$((n + 1))-link
ln -s "$1" $profiles/$gen
ln -s $gen $profiles/default.new
mv -T $profiles/default.new $profiles/default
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
s6-rc -u change default
