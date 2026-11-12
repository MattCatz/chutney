# Onion's device model: 354, the Plus, when the AXP answers.
axp 0 > /dev/null 2>&1 && model=354 || model=283
printf %s "$model" > /tmp/deviceModel
exit 0
