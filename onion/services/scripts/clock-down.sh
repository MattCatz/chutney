# The time clock.sh restores next boot. A clock behind the saved time is
# one that was never set, and would undo the last good save.
f=/mnt/SDCARD/Saves/CurrentProfile/saves/currentTime.txt
t=0
[ -f $f ] && t=$(cat $f)
now=$(date +%s)
[ "$now" -gt "$t" ] 2> /dev/null && echo $now > $f
exit 0
