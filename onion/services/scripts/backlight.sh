# The backlight PWM at MainUI's brightness; .pwmfrequency 0-9 is 100-1000 Hz.
b=$(jq -r '.brightness // empty' /appconfigs/system.json)
raw=$(awk "BEGIN { print int(3 * exp(0.350656 * $b) + 0.5) }")
f=/mnt/SDCARD/.tmp_update/config/.pwmfrequency
freq=800
[ -s $f ] && freq=$((($(cat $f) + 1) * 100))
p=/sys/class/pwm/pwmchip0
[ -d $p/pwm0 ] || echo 0 > $p/export
echo $freq > $p/pwm0/period
echo $raw > $p/pwm0/duty_cycle
echo 1 > $p/pwm0/enable
exit 0
