# Onion's applet sources with every code path pointed at the store (sed -E).
# /mnt/SDCARD/.tmp_update and /mnt/SDCARD/miyoo/app stay data dirs.
s#cd /mnt/SDCARD/\.tmp_update/bin; \./easter#@bin@/easter#g
# a program by name is wherever the store has it; a name built at run
# time (%s) is one of the applets
s#/mnt/SDCARD/\.tmp_update/bin/([A-Za-z0-9_.+-])#@bin@/\1#g
s#/mnt/SDCARD/\.tmp_update/bin/#@onion@/bin/#g
s#/mnt/SDCARD/\.tmp_update/(script|res|onionVersion)#@onion@/share/chutney/\1#g
s#"/mnt/SDCARD/App/PackageManager/data/"#"@onion@/share/chutney/packages/"#g
# no LD_PRELOAD: programs that make sound link libpadsp themselves
s#LD_PRELOAD=/mnt/SDCARD/miyoo/app/\.\./lib/libpadsp\.so ##g
s#"/mnt/SDCARD/miyoo/app/%s"#"@deps@/bin/%s"#g
s#"%s/miyoo/lib/libgamename\.so", base_dir_path#"@deps@/lib/libgamename.so"#g
s#cd /customer/app/ ; \./axp_test#@bin@/axp_test#g
s#/config/riu_r#@bin@/riu_r#g
s#/customer/app#@deps@/share/miyoo/app#g
# paths relative to the sysdir the applets are started in
s#"res/#"@onion@/share/chutney/res/#g
s#([" ])\./bin/([A-Za-z0-9_.+-])#\1@bin@/\2#g
s#([" ])\./bin/#\1@onion@/bin/#g
s#^\#define SCRIPT_DIR "\./script"#\#define SCRIPT_DIR "@onion@/share/chutney/script"#
# the buttons are /dev/input/keys (mdev.conf): the vibrator is an input
# device too, and comes first
s#"/dev/input/event0"#"/dev/input/keys"#g
