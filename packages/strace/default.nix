{ stdenv, fetchurl, buildPackages, perl }:

# Kept out of the profile: copied to /tmp when tracing. No libunwind or
# elfutils, so no -k stacks.
stdenv.mkDerivation rec {
  pname = "strace";
  version = "6.19";

  src = fetchurl {
    url = "https://strace.io/files/${version}/strace-${version}.tar.xz";
    hash = "sha256-4HbIUe7AlySG7IQhZP3FRUf50Xq9PRRJ3osSD10pkUM=";
  };

  depsBuildBuild = [ buildPackages.stdenv.cc ];
  nativeBuildInputs = [ perl ];

  # mpers is for a 64-bit strace tracing 32-bit programs
  configureFlags = [ "--enable-mpers=no" ];
  enableParallelBuilding = true;

  installPhase = ''
    install -Dm755 src/strace $out/bin/strace
  '';
}
