#!/bin/sh
# Onion's network switchboard as Tweaks calls it.
# FTP, Samba and Telnet are not supported.
sysdir=/mnt/SDCARD/.tmp_update
c=$sysdir/config
export PATH=@path@:/bin
logfile=update_networking
. @onion@/share/chutney/script/log.sh
sync_net=@onion@/share/chutney/script/network/network-sync.sh

flag_off() { [ -f "$c/.$1" ] && mv -f "$c/.$1" "$c/.$1_"; }

case "$1" in
check | save | restore)
    $sync_net
    ;;
ssh)
    # auth on or off takes a restart: sshd.sh reads the flag at start
    [ "$2" = authed ] && s6-rc -b -d change sshd
    $sync_net
    ;;
ntp)
    # a fresh sync each time it is switched on
    s6-rc -b -d change ntp
    $sync_net
    ;;
hotspot)
    log "$1: not in this build"
    flag_off ${1}State
    ;;
disableall)
    for f in sshState authsshState; do
        flag_off $f
    done
    $sync_net
    ;;
full_reset)
    for f in sshState authsshState; do
        flag_off $f
    done
    rm -f $c/.net_service_restart.json
    $sync_net
    ;;
*)
    echo "Usage: $0 {check|ssh|ntp|hotspot|disableall|save|restore|full_reset} [toggle|authed]"
    exit 1
    ;;
esac
