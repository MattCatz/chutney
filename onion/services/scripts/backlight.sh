# The device tree's levels 1-11 are Onion's 0-10.
b=$(jq -r '.brightness // empty' /appconfigs/system.json)
echo $((b + 1)) > /sys/class/backlight/backlight/brightness
exit 0
