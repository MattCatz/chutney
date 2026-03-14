{ onionSrc ? null }:

let
  nativePkgs = import <nixpkgs> {};
  crossPkgs = import <nixpkgs> {
    crossSystem = {
      config = "armv7l-unknown-linux-gnueabihf";
    };
    overlays = [
      (import ./sdl.nix)
    ];
  };

  resolvedOnionSrc = if onionSrc != null then onionSrc else nativePkgs.fetchFromGitHub {
    owner = "MattCatz";
    repo  = "Onion";
    rev   = "3cdfc88407c23687b858a384e16853157bce4dda";
    hash  = "sha256-5bicZN1N2k/zGwgTyyNNF5JremHaEqBSV3dD8q+VFqI=";
  };

  libmi = crossPkgs.callPackage ./mi.nix {};
  retroarch = crossPkgs.callPackage ./retroarch.nix { inherit libmi; };
  onion = crossPkgs.callPackage ./onion.nix { inherit libmi; onionSrc = resolvedOnionSrc; };
  onionRuntime = crossPkgs.callPackage ./onion-runtime.nix { onionSrc = resolvedOnionSrc; };


  tarball = crossPkgs.stdenv.mkDerivation {
    name = "OnionOS";
    nativeBuildInputs = [
      nativePkgs.gnutar
      nativePkgs.gzip
    ];

    closure = nativePkgs.closureInfo {
      rootPaths = [ libmi retroarch onionRuntime ] ++ onion;
    };

    buildCommand = ''
      mkdir -p $out
      tar czf $out/outputs.tar.gz -T $closure/store-paths
    '';
  };
in
  tarball