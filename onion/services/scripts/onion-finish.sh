# The rest of the UI session once runtime.sh is gone. s6 signals only run's
# process (runtime.sh, leader of the service's process group); MainUI, a
# game or an app it started keeps running, holding the card and the MI
# drivers, unless stopped here. SIGTERM: MainUI then closes MI GFX (a
# SIGKILLed one leaks it, see onion/applets/kill-mainui-term.patch) and
# RetroArch saves. SIGKILL for what is left after 8 s, inside onion's
# timeout-finish.
g=$(cat /run/onion.pgid 2> /dev/null) || exit 0
rm -f /run/onion.pgid
group() {
    for s in /proc/[0-9]*/stat; do
        read -r x < "$s" 2> /dev/null || continue
        set -- ${x##*) }   # state ppid pgrp ...; comm may hold spaces
        [ "$3" = "$g" ] && { p=${s#/proc/}; echo "${p%/stat}"; }
    done
}
now() { read -r up idle < /proc/uptime; echo "${up%.*}"; }
pids=$(group)
[ -n "$pids" ] || exit 0
kill -TERM $pids
end=$(($(now) + 8))
while [ "$(now)" -lt $end ]; do
    sleep 0.2
    pids=$(group)
    [ -n "$pids" ] || exit 0
done
kill -KILL $pids
exit 0
