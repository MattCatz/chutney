#!/bin/sh
# inotifyd's handler for the card's root (EVENT DIR NAME).
[ "$3" = system.json ] && exec @onion@/share/chutney/script/network/network-sync.sh
exit 0
