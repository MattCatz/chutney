# Icons follow the theme MainUI has selected.
sysdir=/mnt/SDCARD/.tmp_update
cd $sysdir/logs 2> /dev/null || cd $sysdir
system_theme=$(jsonval theme)
active_theme=$(cat $sysdir/config/active_theme 2> /dev/null)
if [ "$system_theme" = ./ ] || [ "$system_theme" != "$active_theme" ] || [ ! -d "$system_theme" ]; then
    themeSwitcher --reapply_icons
fi
exit 0
