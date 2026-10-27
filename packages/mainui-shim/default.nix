{ stdenv, pkg-config, SDL }:

# MainUI on sdl12-compat: opaque screen blits, serialized presents (mainui-shim.c).
# Loaded ahead of libSDL (miyoo-blobs' patchelf --add-needed).
stdenv.mkDerivation {
  pname = "mainui-shim";
  version = "0.1";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ SDL ];
  buildPhase = ''
    $CC -O2 -Wall -Wextra -shared -fPIC -o libmainui-shim.so mainui-shim.c $($PKG_CONFIG --cflags --libs sdl) -ldl
  '';
  installPhase = ''
    install -D -m 755 libmainui-shim.so $out/lib/libmainui-shim.so
  '';
}
