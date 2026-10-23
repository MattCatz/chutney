# 8188fu is loaded at boot and binds when the chip appears on USB.
axp_test wifion
for i in 1 2 3 4 5 6 7 8 9 10; do
    ifconfig wlan0 > /dev/null 2>&1 && break
    sleep 0.5
done
ifconfig wlan0 up || exit 1
iw dev wlan0 set power_save off
exit 0
