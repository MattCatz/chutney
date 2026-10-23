{ lib, stdenv, buildPackages, linuxSrc, bison, flex }:

# Static perf for record/stat on the unit only; analysis happens off the unit
# (perf report --symfs, --kallsyms=System.map), so every optional library is
# off. Kept out of the profile: copied to /tmp when profiling.
stdenv.mkDerivation {
  pname = "perf";
  version = linuxSrc.version;
  src = linuxSrc.src;

  nativeBuildInputs = [ bison flex ];

  postPatch = ''
    patchShebangs tools/perf tools/scripts
  '';

  makeFlags = [
    "-C" "tools/perf"
    "ARCH=arm"
    "CROSS_COMPILE=${stdenv.cc.targetPrefix}"
    "HOSTCC=${buildPackages.stdenv.cc}/bin/cc"
    "LDFLAGS=-static"
    "WERROR=0"
    "prefix=${placeholder "out"}"
    "NO_LIBPYTHON=1" "NO_LIBPERL=1" "NO_GTK2=1" "NO_SLANG=1"
    "NO_LIBELF=1" "NO_LIBDW=1" "NO_LIBUNWIND=1" "NO_LIBDW_DWARF_UNWIND=1"
    "NO_LIBNUMA=1" "NO_LIBAUDIT=1" "NO_LIBCRYPTO=1" "NO_LIBCAP=1"
    "NO_LIBBPF=1" "NO_BPF_SKEL=1" "NO_LIBTRACEEVENT=1" "NO_JEVENTS=1"
    "NO_ZLIB=1" "NO_LZMA=1" "NO_ZSTD=1" "NO_LIBBABELTRACE=1" "NO_DEMANGLE=1"
    "NO_LIBLLVM=1" "NO_CAPSTONE=1" "NO_SDT=1" "NO_LIBPFM4=1"
    "NO_LIBDEBUGINFOD=1" "NO_SHELLCHECK=1"
  ];

  buildFlags = [ "perf" ];   # the dlfilter plugins are shared objects
  enableParallelBuilding = true;

  installPhase = ''
    install -Dm755 tools/perf/perf $out/bin/perf
  '';
}
