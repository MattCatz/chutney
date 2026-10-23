# udhcpc is up, not necessarily bound, so wait for the lease a little.
for i in $(seq 20); do
    ifconfig wlan0 2> /dev/null | grep -q 'inet addr:' && break
    sleep 1
done
export TZ=$(cat /mnt/SDCARD/.tmp_update/config/.tz 2> /dev/null)
playActivity stop_all
ntpd -n -q -p pool.ntp.org && hwclock -w
rc=$?
# clock.sh starts the next boot from this
[ $rc = 0 ] && date +%s > /mnt/SDCARD/Saves/CurrentProfile/saves/currentTime.txt
playActivity resume
exit $rc
