{ callPackage, buildPackages, fetchFromGitHub }:

# Each port needs its ROM at build time (a requireFile input); keep those
# out of cachix.
let
  src = fetchFromGitHub {
    owner = "mr-finster";
    repo = "miyoo64";
    rev = "b2ec3cb83bf81ca4c34862414b57d07e704f91a0";
    sparseCheckout = [ "mario-kart-64" ];
    hash = "sha256-k0PK1rXOx9zohz1Qalt3/VrqtvvzlnJZOXRk1vfc1RA=";
  };
  torch = buildPackages.callPackage ./torch.nix {};
in
{
  inherit torch;
  mario-kart-64 = callPackage ./mario-kart-64.nix { inherit src torch; };
  mario-kart-64-dbg = callPackage ./mario-kart-64.nix { inherit src torch; debugInfo = true; };
  ocarina-of-time = callPackage ./ocarina-of-time.nix { };
  ocarina-of-time-ubsan = callPackage ./ocarina-of-time.nix { ubsan = true; };
}
