#!/bin/sh
# Until this has run, the card's Nix sees the seed's paths as invalid, and a
# garbage collection would delete every one of them. Never fails, so Onion
# still starts: a registration that does not load stays for the next boot.
R=/mnt/store/var/nix/seed-registration
[ -f $R ] || exit 0
/nix/profile/bin/nix-store --load-db < $R && rm $R
exit 0
