#!/bin/sh
# MainUI and the Package Manager run launcher scripts from the card
# (/mnt/SDCARD/{App,Emu,RApp}/<dir>/...). Every one the store carries becomes
# a shim that execs the store copy, so the card holds no launcher code. Only
# directories already on the card (installed packages) are touched.
L=/nix/profile/share/chutney/launch
cd "$L" 2> /dev/null || exit 0
# -L: with more than one package providing launchers, the profile's tree is
# symlinks to each package's directories
find -L . -type f -name '*.sh' | while read -r f; do
    f=${f#./}
    card="/mnt/SDCARD/$f"
    [ -d "$(dirname "$card")" ] || continue
    shim="#!/bin/sh
exec $L/$f \"\$@\""
    if [ "$(cat "$card" 2> /dev/null)" != "$shim" ]; then
        printf '%s\n' "$shim" > "$card" && chmod 755 "$card"
    fi
done
