cd /mnt/SDCARD/.tmp_update/logs 2> /dev/null || exit 0
rm -f MainUI.log gameSwitcher.log keymon.log game_list_options.log dnsmasq.log \
    ftp.log runtime.log update_networking.log easy_netplay.log
exit 0
