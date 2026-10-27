{ runCommand
, kernel
}:

# (device/kernel) and carried apart from it like chutney-drm's. Loads after
# mhal.ko.
runCommand "chutney-snd" { } ''
  mkdir -p $out/modules/4.9.84
  cp ${kernel}/modules/4.9.84/chutney_snd.ko $out/modules/4.9.84/
''
