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

  buildInputs = [ stdenv.cc.cc.lib ];   # libgcc_s for libssgfx.so, resolved by autoPatchelf
  nativeBuildInputs = [
    autoPatchelfHook
  ];

  installPhase = ''
    runHook preInstall
    
    mkdir -p $out/lib $out/include
    
    # The tarball's MI libraries are an older Mini (283) build whose structs
    # differ from the Plus's modules (MI_AO_QueryChnStat returns garbage); only its headers are used.
    for f in ${./mi}/libmi_*.so; do install -m 755 $f $out/lib/$(basename $f); done
    cp usr/lib/libshmvar.so $out/lib/
    cp usr/lib/libssgfx.so $out/lib/      # loaded by libmi_gfx on the Plus; RetroArch's MI_GFX video needs it
    # libmi_ao dlopens these by name
    install -m 755 ${./libAPC_LINUX.so} $out/lib/libAPC_LINUX.so
    install -m 755 ${./libSRC_LINUX.so} $out/lib/libSRC_LINUX.so
    install -m 755 ${./libg711.so} $out/lib/libg711.so
    install -m 755 ${./libg726.so} $out/lib/libg726.so
    
    cp -r usr/include/mi_*.h $out/include/
    
    runHook postInstall
  '';

  # dlopen searches the calling library's RUNPATH; libmi_ao has none
  postFixup = ''
    patchelf --add-rpath $out/lib $out/lib/libmi_ao.so
  '';

  meta = with lib; {
    description = "Miyoo Sigmastar MI Libraries";
    homepage = "https://github.com/shauninman/miyoomini-toolchain-buildroot";
    platforms = platforms.linux;
  };
}