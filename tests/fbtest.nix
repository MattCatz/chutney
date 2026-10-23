{ stdenv, sdl3 }:

# Smoke test for the sdl3 chutney (KMS) driver: run on the unit, not part of the profile.
stdenv.mkDerivation {
  pname = "fbtest";
  version = "0.1";
  src = ./.;
  buildInputs = [ sdl3 ];
  buildPhase = ''
    $CC -O2 -Wall -o fbtest fbtest.c $(pkg-config --cflags --libs sdl3 2>/dev/null || echo "-I${sdl3.dev}/include -L${sdl3}/lib -lSDL3")
  '';
  installPhase = ''
    install -D -m 755 fbtest $out/bin/fbtest
  '';
}
