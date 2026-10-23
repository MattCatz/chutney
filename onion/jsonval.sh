#!/bin/sh
# jsonval <key>: one value from Miyoo's settings, as the firmware's jsonval
# printed it (strings bare, numbers plain, nothing for a missing key).
# Onion's scripts read theme, vol, mute, brightness and wifi this way.
exec @jq@ -r --arg k "$1" '.[$k] | if . == null then empty else . end' /appconfigs/system.json
