{ stdenv
, fetchurl
, autoPatchelfHook
, zlib
}:

# The prebuilt Arm GNU toolchain Miyoo built the stock kernel with. Kernels
# are built with it, not with nixpkgs' cross compiler, so the proprietary
# modules keep loading (same compiler => same struct layouts and ABI).
stdenv.mkDerivation {
  pname = "gcc-arm-linux-gnueabihf";
  version = "8.2-2018.08";
  src = fetchurl {
    url = "https://developer.arm.com/-/media/Files/downloads/gnu-a/8.2-2018.08/gcc-arm-8.2-2018.08-x86_64-arm-linux-gnueabihf.tar.xz";
    hash = "sha256-Wz8g4TJ+3DBz5UWlvT0V8z5/lBgf9ON6dulZJMG0Obk=";
  };
  nativeBuildInputs = [ autoPatchelfHook ];
  buildInputs = [ stdenv.cc.cc.lib zlib ];
  autoPatchelfIgnoreMissingDeps = true;   # the ARM sysroot inside is not for this host
  dontBuild = true;
  dontStrip = true;
  installPhase = ''
    mkdir -p $out
    cp -r . $out/
  '';
}
