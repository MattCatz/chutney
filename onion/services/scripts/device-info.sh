# Onion's device facts, which every Onion program reads from /tmp: the model
# (354, the Plus, when the AXP answers) and the chip serial. The panel
# resolution is screen-resolution's.
axp 0 > /dev/null 2>&1 && model=354 || model=283
printf %s "$model" > /tmp/deviceModel
printf %s "$(read_uuid)" > /tmp/deviceSN
exit 0
