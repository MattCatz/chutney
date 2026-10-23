{ callPackage, callPackages, padsp }:

let
  retroarch = callPackage ./retroarch.nix { inherit padsp; };
in
{
  inherit retroarch;
  # callPackages: overrides go on each core, so the set holds only cores
  cores = callPackages ./retroarch-cores.nix { inherit retroarch; };
}
