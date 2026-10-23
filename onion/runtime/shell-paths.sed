# Onion's shell code with every code path pointed at the store (sed -E).
# .tmp_update, miyoo/app and RetroArch stay data dirs on the card.
# placeholders (onion/pin.py). Applied with sed -E to runtime.sh, the scripts and the package launchers. The card keeps
# data only: .tmp_update stays the writable sysdir (config, logs,
# cmd_to_run.sh, flags), miyoo/app the MainUI data dir, RetroArch the
# RetroArch data dir.

# Every program is linked against the store, Miyoo's included: no library
# search path.
s#^([[:space:]]*)export LD_LIBRARY_PATH=.*$#\1unset LD_LIBRARY_PATH#
s#LD_LIBRARY_PATH=("[^"]*"|[^ "]*)( |$)##g
# No LD_PRELOAD either: programs that make sound carry libpadsp as a
# dependency, and a preloaded store library would reach the rootfs busybox.
s#LD_PRELOAD=("[^"]*libpadsp[^"]*"|[^ "]*libpadsp\.so)( |$)##g

s#(\$miyoodir|/mnt/SDCARD/miyoo|/customer)/app/(audioserver|wpa_supplicant|wpa_cli|jsonval|axp_test)#@bin@/\2#g
s#(\$miyoodir|/mnt/SDCARD/miyoo)/lib#@deps@/lib/miyoo#g
s#PATH="\$miyoodir/app:#PATH="#g
s#:/config:/customer/app"#"#g

s#(\$sysdir|/mnt/SDCARD/\.tmp_update)/bin/#@bin@/#g
s#(\$sysdir|/mnt/SDCARD/\.tmp_update)/bin([:"]|$)#@path@\2#g
s#(\$sysdir|/mnt/SDCARD/\.tmp_update)/(script|res|onionVersion)#@onion@/share/chutney/\2#g
s#(\$sysdir|/mnt/SDCARD/\.tmp_update)/lib#@deps@/lib#g
s#(^|[ ;"(])\./bin/#\1@bin@/#g
s#(^|[ ;"(])\./script/#\1@onion@/share/chutney/script/#g

s#\$progdir/\.\./\.\./RetroArch/\.retroarch/cores/#@deps@/lib/retroarch/cores/#g
s#/mnt/SDCARD/RetroArch/\.retroarch/cores([/"])#@deps@/lib/retroarch/cores\1#g
s#([ "=])\.retroarch/cores/#\1@deps@/lib/retroarch/cores/#g
s#\$progdir/\.\./\.\./RetroArch/retroarch( |$)#retroarch\1#g
s#(^|[ ;"(])\./retroarch( |$)#\1retroarch\2#g
