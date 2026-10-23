#!/bin/sh
# inotifyd's handler for the card's root (EVENT DIR NAME).
# written means MainUI's settings, Wi-Fi among them, may have changed.
[ "$3" = system.json ] && exec @onion@/share/chutney/script/network/network-sync.sh
exit 0
