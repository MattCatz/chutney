# runtime.sh's save_settings: this unit's copy of system.json, kept on the
# card by serial. Onion's own shutdown has usually moved it there already.
[ -f /mnt/SDCARD/system.json ] &&
    cp -f /mnt/SDCARD/system.json "/mnt/SDCARD/.tmp_update/config/system/$(cat /tmp/deviceSN).json"
exit 0
