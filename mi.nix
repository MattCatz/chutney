{ lib
, stdenv
, fetchurl
, autoPatchelfHook
}:

stdenv.mkDerivation rec {
  pname = "libmi";
  version = "v0.0.3";

  src = fetchurl {
    url = "https://github.com/shauninman/miyoomini-toolchain-buildroot/raw/30e0e41f859f81b7ec390be34006ab1ba5f12f80/support/my283.tar.xz";
    hash = "sha256-Z8Lcx6rBg8Hj3Yk9uzwvE471muj8c4t6JmyY5n8ywDg=";
  };

  nativeBuildInputs = [
    autoPatchelfHook
  ];

  installPhase = ''
    runHook preInstall
    
    mkdir -p $out/lib $out/include
    
    cp -r usr/lib/libmi* $out/lib/
    
    cp -r usr/include/mi_*.h $out/include/
    
    runHook postInstall
  '';

  meta = with lib; {
    description = "Miyoo Sigmastar MI Libraries";
    homepage = "https://github.com/shauninman/miyoomini-toolchain-buildroot";
    platforms = platforms.linux;
  };
}