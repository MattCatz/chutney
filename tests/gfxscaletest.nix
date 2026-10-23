{ stdenv, libmi }:

# MI GFX scaling probe (nearest or filtered, blit cost): run on the unit,
# not part of the profile.
stdenv.mkDerivation {
  pname = "gfxscaletest";
  version = "0.1";
  src = ./.;
  buildInputs = [ libmi ];
  buildPhase = ''
    $CC -O2 -Wall -o gfxscaletest gfxscaletest.c -I${libmi}/include -L${libmi}/lib -lmi_gfx -lmi_sys -lmi_common
  '';
  installPhase = ''
    install -D -m 755 gfxscaletest $out/bin/gfxscaletest
  '';
}
