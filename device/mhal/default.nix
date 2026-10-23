{ runCommand, python3 }:

# Miyoo's mhal.ko (the unit's /config/modules/4.9.84, md5 c4c458ec...) with
# exports it defines but leaves out (export.py): MApi_GFX_SetNearestMode, the
# GE's nearest-neighbour stretch, which mi_gfx never sets (n64.md, MI GFX).
runCommand "mhal" { nativeBuildInputs = [ python3 ]; } ''
  install -d $out/modules/4.9.84
  python3 ${./export.py} ${./mhal.ko} $out/modules/4.9.84/mhal.ko MApi_GFX_SetNearestMode
''
