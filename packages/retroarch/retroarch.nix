{ lib
, fetchFromGitHub
, retroarch-bare
, pkg-config
, sdl3
, miyoo354 ? true   # Plus; false builds the Mini, which has no Wi-Fi
}:

# v1.22.2 for its rcheevos 12.1, which reworked achievement evaluation
# (nixpkgs' 1.21 bundles 11.6).
(retroarch-bare.override {
  withGamemode = false;
  withVulkan = false;
  withWayland = false;
}).overrideAttrs (o: {
  pname = if miyoo354 then "retroarch-miyoo354" else "retroarch-miyoo283";
  version = "1.22.2";
  src = fetchFromGitHub {
    owner = "libretro";
    repo = "RetroArch";
    rev = "v1.22.2";
    hash = "sha256-+3jgoh6OVbPzW5/nCvpB1CRgkMTBxLkYMm6UV16/cfU=";
  };

  patches = [
    ./patches/0001-command-add-SAVE_STATE_SLOT.patch
    ./patches/0002-command-add-PAUSE-and-UNPAUSE.patch
    ./patches/0003-command-GET_STATUS-without-system_id.patch
    ./patches/0004-file_path-application-dir-on-the-card.patch
    ./patches/0005-oss-open-dev-dsp-through-libpadsp.patch
    ./patches/0006-qb-detect-SDL3.patch
    ./patches/0007-input-sdl_chutney-input-and-joypad.patch
    ./patches/0008-gfx-sdl_chutney-video-driver.patch
    ./patches/0009-command-PAUSE-writes-the-runtime-log.patch
    ./patches/0010-cheevos-hash-the-content-on-a-task-thread.patch
    ./patches/0011-rcheevos-depth-check-when-matching-modified-memrefs.patch
    ./patches/0012-rcheevos-index-a-pool-s-memrefs.patch
    ./patches/0013-cheevos-handle-the-game-data-on-the-task-thread.patch
    ./patches/0014-tinyalsa-keep-the-kernel-s-appl_ptr-on-a-write-stream.patch
  ];

  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ sdl3 ];   # zlib, mbedTLS and FLAC are RetroArch's own copies

  configureFlags = [
    "--enable-neon"
    "--enable-oss"
    "--enable-sdl3"
    "--enable-networking"
    "--enable-rgui"
    "--disable-materialui" "--disable-xmb" "--disable-ozone"
    "--disable-x11" "--disable-wayland" "--disable-libdecor" "--disable-kms" "--disable-egl"
    "--disable-opengl" "--disable-opengl1" "--disable-opengl_core" "--disable-vulkan"
    "--disable-vulkan_display" "--disable-glsl" "--disable-slang" "--disable-glslang"
    "--disable-spirv_cross" "--disable-shaderpipeline" "--disable-cg" "--disable-vg"
    "--disable-sdl" "--disable-sdl2"
    "--disable-alsa" "--enable-tinyalsa" "--disable-pulse" "--disable-pipewire" "--disable-jack"
    "--disable-rsound" "--disable-roar" "--disable-audioio"
    "--disable-qt" "--disable-ffmpeg" "--disable-freetype" "--disable-udev" "--disable-libusb"
    "--disable-systemd" "--disable-v4l2" "--disable-videoprocessor" "--disable-cdrom"
    "--disable-crtswitchres" "--disable-sixel" "--disable-parport" "--disable-imageviewer"
    "--disable-discord" "--disable-translate" "--disable-accessibility" "--disable-test_drivers"
    # the online updater stays for Update Cheats
    "--disable-update_cores" "--disable-update_core_info" "--disable-update_assets"
  ] ++ lib.optionals (!miyoo354) [
    "--disable-cheevos" "--disable-netplaydiscovery" "--disable-online_updater"
  ];

  # the Makefile's default is -O3; the cores build at -O2
  env = (o.env or { }) // { CFLAGS = "-O2"; CXXFLAGS = "-O2"; };

  # The debug output, which nothing references, stays on the build machine:
  # read unit core dumps with the cross gdb and `set debug-file-directory $debug/lib/debug`.
  separateDebugInfo = true;
  stripAllList = [ "bin" ];   # the symbol table too; the debug output has it
  # the debug output would add --sbindir and the rest, which configure refuses
  setOutputFlags = false;

  meta = o.meta // {
    description = "RetroArch for the Miyoo Mini${lib.optionalString miyoo354 " Plus"}";
    platforms = lib.platforms.linux;
  };
})
