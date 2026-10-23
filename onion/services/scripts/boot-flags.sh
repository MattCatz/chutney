# No hotspot or VNC server carried over from the last boot.
c=/mnt/SDCARD/.tmp_update/config
rm -f $c/.hotspotState $c/.vncServer
if [ -f $c/filebrowser/first.run ]; then
    filebrowser config set --branding.name Onion -d $c/filebrowser/filebrowser.db
    filebrowser config set --branding.files $c/filebrowser/theme -d $c/filebrowser/filebrowser.db
    rm $c/filebrowser/first.run
fi
exit 0
