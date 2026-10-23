# Brings the network services in line at boot (after the boot transaction:
# s6-rc -b waits for its lock), then whenever system.json is written, which
# is how MainUI's Wi-Fi switch lands.
sync_net=@onion@/share/chutney/script/network/network-sync.sh
$sync_net
exec inotifyd @onion@/share/chutney/script/network/network-event.sh /mnt/SDCARD:wy
