#!/bin/sh
# Brings the s6 network services (onion/services) in line with Onion's
# settings: MainUI's Wi-Fi switch (system.json) and Tweaks' SSH flag. Run at
# boot and on system.json writes (network-watch), at UI state changes after
# a Wi-Fi switch (runtime.sh) and for Tweaks (update_networking.sh).
# Idempotent; s6-rc -b serialises concurrent callers.
# ntp comes up with Wi-Fi whatever Tweaks' NTP flag says: without it the
# clock is the last saved time, and TLS rejects every certificate.
export PATH=@path@:/bin
c=/mnt/SDCARD/.tmp_update/config
up=
down=
if [ "$(jsonval wifi)" = 1 ]; then
    up="wpa_supplicant udhcpc ntp achivmentsd-sync"
    if [ -f "$c/.sshState" ]; then up="$up sshd"; else down=sshd; fi
else
    down=wifi
fi
[ -z "$down" ] || s6-rc -b -d change $down
[ -z "$up" ] || s6-rc -b -u change $up
exit 0
