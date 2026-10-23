# The panel resolution, which display_init() in keymon, batmon and the UI reads.
res=$(cat /sys/devices/platform/chutney-drm/timing 2> /dev/null)
[ -n "$res" ] || touch /tmp/get_screen_resolution_failed
if [ "$res" = 752x560 ]; then
    touch /tmp/new_res_available
else
    res=640x480
fi
printf %s "$res" > /tmp/screen_resolution
exit 0
