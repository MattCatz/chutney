f=/mnt/SDCARD/cachefile
if [ ! -e $f ]; then
    dd if=/dev/zero of=$f bs=1M count=128 && mkswap $f
fi
swapon $f
exit 0
