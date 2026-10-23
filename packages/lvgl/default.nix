{ stdenv
, fetchFromGitHub
, cmake
, pkg-config
, python3
, libevdev
, linuxHeaders
, chutneyDrmHeaders
, libpng
}:

# The config is baked into the build: an application must compile against
# the installed lvgl/config/lv_conf.h, never its own.
stdenv.mkDerivation (finalAttrs: {
  pname = "lvgl";
  version = "9.6.0";

  src = fetchFromGitHub {
    owner = "lvgl";
    repo = "lvgl";
    rev = "v${finalAttrs.version}";
    hash = "sha256-CF+Vd0f+oONispeiPZpnnLwlBm/EQsJWa177SgNB9Oo=";
  };

  # nixpkgs' CMAKE_INSTALL_*DIR are absolute, which lvgl.pc.in's ${prefix}/
  # joins break.
  postPatch = ''
    install -D -m 644 ${./lv-chutney-drm/lv_chutney_drm.c} src/drivers/display/chutney_drm/lv_chutney_drm.c
    install -D -m 644 ${./lv-chutney-drm/lv_chutney_drm.h} include/lvgl/drivers/display/lv_chutney_drm.h
    sed -i '/^#include "drivers\/display\/lv_linux_fbdev.h"$/a #include "drivers/display/lv_chutney_drm.h"' include/lvgl/lvgl.h
    grep -q '^#include "drivers/display/lv_chutney_drm.h"$' include/lvgl/lvgl.h
    substituteInPlace env_support/cmake/lvgl.pc.in \
      --replace-fail '$'{prefix}/@CMAKE_INSTALL_INCLUDEDIR@ @CMAKE_INSTALL_FULL_INCLUDEDIR@ \
      --replace-fail '$'{prefix}/@CMAKE_INSTALL_LIBDIR@ @CMAKE_INSTALL_FULL_LIBDIR@
  '';

  # python3: LV_BUILD_SET_CONFIG_OPTS reads lv_conf.h to decide which
  # optional dependencies (libevdev, libpng) to link
  nativeBuildInputs = [ cmake pkg-config python3 ];
  buildInputs = [ libevdev libpng linuxHeaders chutneyDrmHeaders ];

  cmakeFlags = [
    "-DBUILD_SHARED_LIBS=ON"
    "-DLV_BUILD_CONF_PATH=${./lv_conf.h}"
    "-DLV_BUILD_SET_CONFIG_OPTS=ON"
    "-DLV_FETCH_DEPENDENCIES=OFF"
  ];
  # The Helium blend .S (built, though empty, on ARMv7) has no
  # .note.GNU-stack, which would make every loading process's stack executable
  env.NIX_LDFLAGS = "-z noexecstack";
})
