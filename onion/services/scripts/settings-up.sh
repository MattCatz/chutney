# MainUI's settings (system.json on the FAT, linked from /appconfigs): this
# unit's saved copy if there is one, else /appconfigs', else the defaults;
# then the volume overrides runtime.sh's load_settings applies.
sysdir=/mnt/SDCARD/.tmp_update
model=$(cat /tmp/deviceModel)
uuid=$(cat /tmp/deviceSN)
saved=$sysdir/config/system/$uuid.json
[ -f "$saved" ] && cp -f "$saved" /mnt/SDCARD/system.json
if [ ! -f /mnt/SDCARD/system.json ]; then
    if [ -f /appconfigs/system.json ]; then
        cp -f /appconfigs/system.json /mnt/SDCARD/system.json
    else
        cp -f @onion@/share/chutney/res/miyoo${model}_system.json /mnt/SDCARD/system.json
    fi
fi
if [ -L /appconfigs/system.json ] && [ "$(readlink /appconfigs/system.json)" = /mnt/SDCARD/system.json ]; then
    rm /appconfigs/system.json
fi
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
default_volume=$sysdir/config/.defaultVolume-$uuid
if [ -f "$default_volume" ] && volume=$(printf '%d' "$(cat "$default_volume")"); then
    sed 's/^\s*"vol":\s*[0-9][0-9]*/\t"vol":\t'$volume'/g' /mnt/SDCARD/system.json > system.json.tmp &&
        mv -f system.json.tmp /mnt/SDCARD/system.json
fi
exit 0
