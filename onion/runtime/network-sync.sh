#!/bin/sh
# Brings the s6 network services in line with the Wi-Fi switch and Tweaks'
# SSH flag. Idempotent; s6-rc -b serialises concurrent callers.
# ntp comes up with Wi-Fi whatever Tweaks' NTP flag says: without it the
# clock is the last saved time, and TLS rejects every certificate.
export PATH=@path@:/bin
c=/mnt/SDCARD/.tmp_update/config
up=
down=
if [ "$(jq -r '.wifi // empty' /appconfigs/system.json)" = 1 ]; then
    up="wpa_supplicant udhcpc ntp achivmentsd-sync"
    if [ -f "$c/.sshState" ]; then up="$up sshd"; else down=sshd; fi
else
    down=wifi
fi
[ -z "$down" ] || s6-rc -b -d change $down
[ -z "$up" ] || s6-rc -b -u change $up
exit 0
