{ writeShellScriptBin
, ubootTools
, xz
, python3
, qemu-ssd202d
, kernel
}:

# chutney-ssd202d NOR [qemu args]: a kernel on the ssd202d machine.
# NOR (mtd0.bin..mtd7.bin, or the 16 MiB image they concatenate to) is read
# at run time and never enters the store: appconfigs holds Wi-Fi credentials.
#
#   CHUTNEY_KERNEL   a uImage (xz or lzma payload) to boot, e.g. a dump's
#                    mtd1.bin
#   CHUTNEY_SERIAL   QEMU chardev for UART0
#   CHUTNEY_CARD     an SD card image (QEMU wants a power-of-two size)
#   CHUTNEY_RIU      registers as IPL/U-Boot leave them ("bank register value"
#                    lines, riu_r numbering); without them the kernel finds no
#                    flash. Empty: none.
#   CHUTNEY_AXP      the AXP223's registers as Onion's `axp` tool prints them
#   CHUTNEY_DMESG    file: run CHUTNEY_SECONDS, then write the guest's kernel
#                    log there
let
  ram = 128;   # MiB, the machine's default; the dmesg dump reads all of it
in
writeShellScriptBin "chutney-ssd202d" ''
  set -eu
  [ $# -ge 1 ] || { echo "usage: chutney-ssd202d <mtd dir | NOR image> [qemu args]" >&2; exit 2; }
  src=$1; shift
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  # A harness's timeout SIGKILLs this script, which runs no trap: a watcher
  # outlives it, then kills QEMU (pid $1, if this script is not QEMU itself
  # by exec) and deletes the work directory, which holds the NOR copy.
  reap() {
    ( trap "" INT TERM HUP
      while kill -0 $$ 2> /dev/null; do sleep 1; done
      [ -z "''${1:-}" ] || kill "$1" 2> /dev/null
      rm -rf "$work" ) < /dev/null > /dev/null 2>&1 &
  }
  if [ -d "$src" ]; then
    cat "$src"/mtd{0..7}.bin > "$work/nor.bin"
  else
    cp "$src" "$work/nor.bin"
    chmod u+w "$work/nor.bin"
  fi
  [ "$(stat -c %s "$work/nor.bin")" = 16777216 ] || { echo "$src: not a 16 MiB NOR" >&2; exit 2; }

  # U-Boot hands the kernel its environment's bootargs as an ATAG.
  bootargs=$(${python3}/bin/python3 -I ${./bootargs.py} "$work/nor.bin")

  # QEMU's uImage loader takes no compression or gzip only, so it goes back
  # into a plain uImage with the original name, load and entry.
  k=''${CHUTNEY_KERNEL:-${kernel}/uImage.xz}
  size=$((0x$(od -An -tx1 -j12 -N4 "$k" | tr -d ' \n')))   # ih_size: a partition dump pads past it
  tail -c +65 "$k" | head -c "$size" | ${xz}/bin/xz -dc > "$work/Image"
  name=$(dd if="$k" bs=1 skip=32 count=32 status=none | tr -d '\0')
  load=$(od -An -tx1 -j16 -N4 "$k" | tr -d ' \n')
  entry=$(od -An -tx1 -j20 -N4 "$k" | tr -d ' \n')
  ${ubootTools}/bin/mkimage -A arm -O linux -T kernel -C none -a "0x$load" -e "0x$entry" \
    -n "$name" -d "$work/Image" "$work/uImage" > /dev/null

  qemu=(${qemu-ssd202d}/bin/qemu-system-arm -M ssd202d -m ${toString ram}M
    -kernel "$work/uImage" -append "$bootargs" -nodefaults -display none
    -drive "if=mtd,format=raw,file=$work/nor.bin"
    -serial "''${CHUTNEY_SERIAL:-mon:stdio}" -d unimp)
  if [ -n "''${CHUTNEY_CARD:-}" ]; then
    cp --sparse=always "$CHUTNEY_CARD" "$work/card.img"
    chmod u+w "$work/card.img"
    qemu+=(-drive "if=sd,format=raw,file=$work/card.img")
  fi
  riu=''${CHUTNEY_RIU-${./riu-handover.txt}}
  if [ -n "$riu" ]; then
    qemu+=(-global "ssd202d-unimp.riu-init=$(realpath "$riu")")
  fi
  if [ -n "''${CHUTNEY_AXP:-}" ]; then
    qemu+=(-global "ssd202d-axp223.regs=$(realpath "$CHUTNEY_AXP")")
  fi
  if [ -z "''${CHUTNEY_DMESG:-}" ]; then
    trap - EXIT
    reap
    exec "''${qemu[@]}" "$@"
  fi

  "''${qemu[@]}" -qmp "unix:$work/qmp,server=on,wait=off" "$@" &
  pid=$!
  reap $pid
  for _ in $(seq "''${CHUTNEY_SECONDS:-30}"); do
    kill -0 $pid 2> /dev/null || { echo "QEMU exited early" >&2; exit 1; }
    sleep 1
  done
  ${python3}/bin/python3 -I ${./qmp.py} "$work/qmp" \
    '{"execute": "stop"}' \
    "{\"execute\": \"pmemsave\", \"arguments\": {\"val\": $((0x20000000)), \"size\": $((${toString ram} << 20)), \"filename\": \"$work/ram.bin\"}}" \
    '{"execute": "quit"}'
  wait $pid || true
  ${python3}/bin/python3 -I ${./dmesg.py} "$work/ram.bin" > "$CHUTNEY_DMESG"
''
