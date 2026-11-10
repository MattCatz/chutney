{ runCommand
, kernel
}:

runCommand "chutney-snd" { } ''
  mkdir -p $out/modules/4.9.84
  cp ${kernel}/modules/4.9.84/chutney_snd.ko $out/modules/4.9.84/
''
