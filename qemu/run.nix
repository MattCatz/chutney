{ writeShellScriptBin
, qemu
, kernel
, rootfs
, card
}:

# The serial console is on stdio (Ctrl-A X quits) unless
# CHUTNEY_SERIAL names another QEMU chardev, e.g. unix:/tmp/s,server=on.
# CHUTNEY_CARD boots another card image (copied, never written).
writeShellScriptBin "chutney-qemu" ''
  set -eu
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  install -m 644 "''${CHUTNEY_CARD:-${card}/card.img}" "$work/card.img"
  exec ${qemu}/bin/qemu-system-arm -M vexpress-a15 -m 256 \
    -display none -serial "''${CHUTNEY_SERIAL:-mon:stdio}" \
    -kernel ${kernel}/zImage -dtb ${kernel}/vexpress-v2p-ca15-tc1.dtb \
    -drive if=sd,format=raw,file="$work/card.img" \
    -drive if=none,id=rootfs,format=raw,readonly=on,file=${rootfs}/rootfs.squashfs \
    -device virtio-blk-device,drive=rootfs \
    -append "console=ttyAMA0 root=/dev/vda ro rootfstype=squashfs init=/sbin/init" \
    "$@"
''
