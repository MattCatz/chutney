{ stdenv, cmake, sqlite, fetchurl, srcOnly, src }:

# These pins must match the ones achivmentsd's CMake fetches. A source dir
# skips FetchContent's PATCH_COMMAND, so uclient's patch is applied here.
let
  dep = name: url: sha256: patches: srcOnly {
    inherit name patches;
    src = fetchurl { inherit url sha256; };
  };
  libubox = dep "libubox"
    "https://github.com/openwrt/libubox/archive/da2d205a5cf3e877c45a2eec488218cbaf452e7d.tar.gz"
    "537d8a547467084d34e693169af985ec536ec0a6998b116c8fc0539be9553568" [ ];
  uclient = dep "uclient"
    "https://github.com/openwrt/uclient/archive/daad21fa2c17cae54d37149bf27bb3dd78e50a3f.tar.gz"
    "bc2cb7822a7f0f1747789796da942b0314ab95ef4927ed58a77f86cc6e2961e2"
    [ "${src}/cmake/patches/uclient-content-length.patch" ];
  ustreamSsl = dep "ustream-ssl"
    "https://github.com/openwrt/ustream-ssl/archive/cea28c5bc43ae80c3531c98f4e4dc67b7dcf0ebb.tar.gz"
    "3ac8e7b4e27f95713f14a0b99d59040c03d9c9bbe850e016b5f0f5781181fd9b" [ ];
  mbedtls = dep "mbedtls"
    "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.4/mbedtls-3.6.4.tar.bz2"
    "ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110" [ ];
  jsonc = dep "json-c"
    "https://s3.amazonaws.com/json-c_releases/releases/json-c-0.18.tar.gz"
    "876ab046479166b869afc6896d288183bbc0e5843f141200c677b3e8dfb11724" [ ];
in
stdenv.mkDerivation {
  pname = "achivmentsd";
  version = "0.1.0";
  inherit src;
  nativeBuildInputs = [ cmake ];
  buildInputs = [ sqlite ];
  cmakeFlags = [
    "-DACHD_BUILD_TESTS=OFF"
    "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"
    "-DFETCHCONTENT_SOURCE_DIR_LIBUBOX=${libubox}"
    "-DFETCHCONTENT_SOURCE_DIR_UCLIENT=${uclient}"
    "-DFETCHCONTENT_SOURCE_DIR_USTREAM_SSL=${ustreamSsl}"
    "-DFETCHCONTENT_SOURCE_DIR_MBEDTLS=${mbedtls}"
    "-DFETCHCONTENT_SOURCE_DIR_JSONC=${jsonc}"
    # the release tarball carries mbedTLS's generated sources; regenerating
    # them wants Python's jinja2 and jsonschema
    "-DGEN_FILES=OFF"
  ];
  postInstall = ''
    mkdir -p $out/libexec/achivmentsd $out/bin
    mv $out/sbin/achivmentsd $out/libexec/achivmentsd/achivmentsd
    rmdir $out/sbin
    # the vendored libraries' own install rules; linked in statically
    rm -rf $out/lib $out/include
    substitute ${../../onion/store-wrapper.sh} $out/bin/achivmentsd --subst-var-by exe $out/libexec/achivmentsd/achivmentsd
    chmod 755 $out/bin/achivmentsd
  '';
}
