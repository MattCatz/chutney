# Without an RTC, the clock restarts from the last time Onion saved; ntp
# corrects it when Wi-Fi is up. Tweaks' addHours offset is not applied: ntp
# stepping it back strands MainUI's exit on a realtime wait.
[ -e /sys/class/rtc/rtc0 ] && touch /tmp/rtc_available
t=0
f=/mnt/SDCARD/Saves/CurrentProfile/saves/currentTime.txt
[ -f $f ] && t=$(cat $f)
[ "$(date +%s)" -lt "$t" ] 2> /dev/null || exit 0
date +%s -s @$t > /dev/null
playActivity stop_all
exit 0
