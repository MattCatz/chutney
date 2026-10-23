#!/bin/sh
# Carve the store partition off the end of the card, then reboot. On a used
# card, files and directories owning tail clusters are rebuilt below the cut first.
DEV=/dev/mmcblk0
SD=/mnt/SDCARD
BIN=$(dirname "$0")/../bin
CARVE=$BIN/carve
LOG=$SD/.tmp_update/logs/nix.log
DUMMY=$SD/.carve-dummy
SIZE=${CARVE_GIB:-1}
log() { echo "$(date '+%F %T') carve: $*" | tee -a "$LOG"; }

[ -b ${DEV}p2 ] && { log "p2 exists, nothing to do"; exit 0; }
[ -x "$CARVE" ] || { log "no $CARVE"; exit 2; }

if ! $CARVE check $DEV $SIZE > /tmp/carve.check; then
  rc=$?; [ $rc -eq 2 ] && { log "check failed:"; cat /tmp/carve.check | tee -a "$LOG"; exit 2; }
  log "tail in use: $(grep -o 'tail_used=[0-9]*' /tmp/carve.check); relocating"

  # Wrap the allocator: grow the dummy until a new chunk lands below the cut.
  : > "$DUMMY"; prev=0; i=0
  while [ $i -lt 400 ]; do
    i=$((i+1))
    dd if=/dev/zero bs=32k count=256 >> "$DUMMY" 2>/dev/null || { log "dummy write failed at chunk $i"; break; }
    sync
    hits=$($CARVE owners $DEV $SIZE | awk -v d="/.carve-dummy" '$3==d {print $2}'); [ -z "$hits" ] && hits=0
    [ "$hits" -eq "$prev" ] && break
    prev=$hits
  done
  log "allocator wrapped after $i chunks"

  mkdir -p /tmp/reloc/old; n=0
  for pass in 1 2 3; do
    $CARVE owners $DEV $SIZE | grep -v '/\.carve-dummy$' | sort -k1,1 -k3 > /tmp/carve.owners
    grep '^F ' /tmp/carve.owners | cut -d' ' -f3- | while IFS= read -r p; do
      f="$SD$p"; [ -f "$f" ] || continue
      mv "$f" /tmp/reloc/x && cp -p /tmp/reloc/x "$f" && rm -f /tmp/reloc/x
    done
    grep '^D ' /tmp/carve.owners | cut -d' ' -f3- | awk '{ print length, $0 }' | sort -rn | cut -d' ' -f2- | while IFS= read -r p; do
      d="$SD$p"; [ -d "$d" ] || continue
      n=$((n+1)); new="$d.carve$n"
      mkdir "$new" || continue
      for e in "$d"/* "$d"/.[!.]* "$d"/..?*; do [ -e "$e" ] && mv "$e" "$new"/; done
      mv "$d" /tmp/reloc/old/$n && mv "$new" "$d"
    done
    sync
    left=$($CARVE owners $DEV $SIZE | grep -vc '/\.carve-dummy$')
    log "relocation pass $pass: $left owners left in tail"
    [ "$left" -eq 0 ] && break
  done
  rm -f "$DUMMY"; sync
  $CARVE check $DEV $SIZE > /tmp/carve.check || { log "tail still in use after relocation:"; cat /tmp/carve.check | tee -a "$LOG"; exit 1; }
fi

log "tail clean: $(grep -o 'cut_cluster=.*' /tmp/carve.check)"
$CARVE apply $DEV $SIZE | tee -a "$LOG" || { log "apply failed"; exit 2; }
sync; sync
log "rebooting"
reboot
