{ stdenv }:

# Reads the page on screen and checks it for an exact 2x (pagecheck.c): run
# on the unit as root, not part of the profile.
stdenv.mkDerivation {
  pname = "pagecheck";
  version = "0.1";
  src = ./.;
  buildPhase = ''
    $CC -O2 -Wall -o pagecheck pagecheck.c
  '';
  installPhase = ''
    install -D -m 755 pagecheck $out/bin/pagecheck
  '';
}
