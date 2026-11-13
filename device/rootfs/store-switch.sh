#!/bin/sh
# The card's store is up (mdev.conf): s6-rc moves onto the profile's database.
# A profile chutney-switch staged becomes the profile once the firmware it was
# built for is flashed; until then the store's firmware-pending bundle comes up
# in place of default: the waiting screen, no UI.
P=/mnt/store/var/nix/profiles
bundle=default
if [ -L $P/pending ]; then
    read -r cmdline < /proc/cmdline
    want=
    read -r want < $P/pending/share/chutney/firmware/id
    case " $cmdline " in
    *" chutney.fw=$want "*)
        [ -n "$want" ] && ln -s "$(readlink $P/pending)" $P/default.new &&
            mv -T $P/default.new $P/default && rm $P/pending && sync ;;
    *)
        bundle=firmware-pending ;;
    esac
fi
# By its store path: a later profile switch cannot change it underneath s6-rc.
db=$(readlink -f /nix/profile/etc/s6-rc/compiled)
# a profile from before the bundle: default
s6-rc-db -c "$db" type $bundle > /dev/null 2>&1 || bundle=default
s6-rc-update -b "$db" && exec s6-rc -v2 -b -u change $bundle
