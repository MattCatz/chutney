ifconfig wlan0 down 2> /dev/null
axp_test wifioff
# The chip leaves USB a moment after its power goes. A wifi-up run before
# wlan0 is gone (a restart) takes the dying interface for the new one.
for i in 1 2 3 4 5 6 7 8 9 10; do
    [ -e /sys/class/net/wlan0 ] || break
    sleep 0.5
done
exit 0
