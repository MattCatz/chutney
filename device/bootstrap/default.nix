{ stdenv
, f2fs-tools
}:

# Files on the FAT side of the card. Built static so nothing here has runtime
# dependencies on the unit.
let
  # Static libselinux.a needs pcre2, which the static link does not pull in;
  # the store carries no SELinux labels.
  f2fs = f2fs-tools.overrideAttrs (o: {
    buildInputs = builtins.filter (p: (p.pname or "") != "libselinux") o.buildInputs;
    configureFlags = (o.configureFlags or [ ]) ++ [ "--without-selinux" ];
  });
in
stdenv.mkDerivation {
  pname = "chutney-device";
  version = "0.1";

  src = ./.;

  buildPhase = ''
    runHook preBuild
    $CC -O2 -static -Wall -o nsrun nsrun.c
    $CC -O2 -static -Wall -o carve carve.c
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -D -m 755 nsrun $out/bin/nsrun
    install -D -m 755 carve $out/bin/carve
    install -D -m 755 ${f2fs}/bin/mkfs.f2fs $out/bin/mkfs.f2fs
    install -D -m 755 nix-run $out/bin/nix-run
    install -D -m 755 bootstrap-carve.sh $out/bin/bootstrap-carve.sh
    install -D -m 755 bootstrap-runtime.sh $out/bin/bootstrap-runtime.sh
    install -D -m 755 startup-nix.sh $out/startup/nix.sh
    runHook postInstall
  '';

  dontStrip = false;
}
