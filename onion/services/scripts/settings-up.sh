# MainUI's settings: system.json on the FAT, which /appconfigs' is a link
# to. A card without one gets stock's own (while /appconfigs' is still a
# file), else the defaults.
model=$(cat /tmp/deviceModel)
if [ ! -s /mnt/SDCARD/system.json ]; then
    if [ ! -L /appconfigs/system.json ] && [ -s /appconfigs/system.json ]; then
        cp -f /appconfigs/system.json /mnt/SDCARD/system.json
    else
        cp -f @onion@/share/chutney/res/miyoo${model}_system.json /mnt/SDCARD/system.json
    fi
fi
[ -L /appconfigs/system.json ] || [ -e /appconfigs/system.json ] ||
    ln -s /mnt/SDCARD/system.json /appconfigs/system.json
cd /tmp
if [ "$model" = 283 ]; then
    if [ ! -f /sys/devices/gpiochip0/gpio/gpio59/direction ]; then
        echo 59 > /sys/class/gpio/export
        echo in > /sys/devices/gpiochip0/gpio/gpio59/direction
    fi
    if [ "$(jq -r '.vol // empty' /appconfigs/system.json)" -ne 20 ] || [ "$(jq -r '.mute // empty' /appconfigs/system.json)" -ne 0 ]; then
        sed -e 's/^\s*"vol":\s*[0-9][0-9]*/\t"vol":\t20/g' -e 's/^\s*"mute":\s*[0-9][0-9]*/\t"mute":\t0/g' \
            /mnt/SDCARD/system.json > system.json.tmp && mv -f system.json.tmp /mnt/SDCARD/system.json
    fi
fi
exit 0
