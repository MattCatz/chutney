[ "$(cat /tmp/deviceModel)" = 354 ] && [ -f /mnt/SDCARD/.tmp_update/config/.lcdvolt ] &&
    @onion@/share/chutney/script/lcdvolt.sh 2> /dev/null
exit 0
