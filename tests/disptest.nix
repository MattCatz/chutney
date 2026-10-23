{ stdenv, libmi }:

# Display-engine scaling probe: run on the unit, not part of the profile.
stdenv.mkDerivation {
  pname = "disptest";
  version = "0.1";
  src = ./.;
  buildInputs = [ libmi ];
  buildPhase = ''
    $CC -O2 -Wall -o disptest disptest.c -I${libmi}/include -L${libmi}/lib -lmi_disp -lmi_sys -lmi_common
  '';
  installPhase = ''
    install -D -m 755 disptest $out/bin/disptest
  '';
}
