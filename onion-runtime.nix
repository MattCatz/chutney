{ lib,
  stdenv,
  onionSrc,
}:

let
  version = "3cdfc88407c23687b858a384e16853157bce4dda";
in

stdenv.mkDerivation {
  pname = "onion-runtime";
  inherit version;

  src = "${onionSrc}/static";

  dontBuild = true;

  installPhase = ''
    runHook preInstall

    mkdir -p $out
    cp -r . $out/

    runHook postInstall
  '';

  meta = with lib; {
    description = "OnionOS static runtime assets (configs, packages, dist files)";
    homepage = "https://github.com/MattCatz/Onion";
    platforms = platforms.linux;
  };
}
