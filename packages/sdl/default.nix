self: super: {
  sdl-config-shim = self.writeShellScriptBin "sdl-config" ''
    case "$1" in
      --version) ${self.pkg-config}/bin/$PKG_CONFIG --modversion sdl ;;
      --cflags) ${self.pkg-config}/bin/$PKG_CONFIG --cflags sdl ;;
      --libs) ${self.pkg-config}/bin/$PKG_CONFIG --libs sdl ;;
      --prefix) ${self.pkg-config}/bin/$PKG_CONFIG --variable=prefix sdl ;;
      *) echo "Usage: sdl-config [--version|--cflags|--libs|--prefix]"; exit 1 ;;
    esac
  '';

  freetype-config-shim = self.writeShellScriptBin "freetype-config" ''
    case "$1" in
      --version) ${self.pkg-config}/bin/$PKG_CONFIG --modversion freetype2 ;;
      --cflags) ${self.pkg-config}/bin/$PKG_CONFIG --cflags freetype2 ;;
      --libs) ${self.pkg-config}/bin/$PKG_CONFIG --libs freetype2 ;;
      --prefix) ${self.pkg-config}/bin/$PKG_CONFIG --variable=prefix freetype2 ;;
      *) echo "Usage: freetype-config [--version|--cflags|--libs|--prefix]"; exit 1 ;;
    esac
  '';

  # The unit has chutney_drm (KMS, no GPU) and OSS (libpadsp to audioserver)
  # and nothing else: no X11, Wayland, PipeWire, PulseAudio, D-Bus, ibus or desktop
  # dialogs. nixpkgs' SDL 1.2 is
  # nixpkgs' SDL 1.2 is sdl12-compat over sdl2-compat over sdl3, so trim at sdl3.
  sdl3 = (super.sdl3.override {
    waylandSupport = false; x11Support = false; drmSupport = false; openglSupport = false;
    ibusSupport = false; dbusSupport = false; libdecorSupport = false; libudevSupport = false;
    pipewireSupport = false; pulseaudioSupport = false; jackSupport = false; sndioSupport = false;
    alsaSupport = false;   # audioserver owns the output; OSS via libpadsp reaches it
    testSupport = false;
    zenity = null; libayatana-appindicator = null;
  }).overrideAttrs (o: if !super.stdenv.hostPlatform.isAarch32 then {
    # the x86_64 sdl3 that build tools use: console build, no device driver
    cmakeFlags = (o.cmakeFlags or []) ++ [ "-DSDL_UNIX_CONSOLE_BUILD=ON" ];
  } else {
    # Our video driver (sdl3-chutney/): chutney_drm dumb buffers shown by page
    # flips, MI GFX for the copy/scale/rotate, SDL's evdev for input; and its
    # renderer, the software one with MI GFX copies and fills. Wired in
    # the way the offscreen driver is; the sed edits mirror what a patch would
    # do and are checked by the build summary printing SDL_CHUTNEY.
    postPatch = (o.postPatch or "") + ''
      mkdir -p src/video/chutney
      cp ${./sdl3-chutney}/SDL_chutneyvideo.c ${./sdl3-chutney}/SDL_chutneyvideo.h ${./sdl3-chutney}/SDL_chutneyrender.c src/video/chutney/
      sed -i '/^set_option(SDL_OFFSCREEN /a set_option(SDL_CHUTNEY            "Use chutney_drm KMS + MI GFX video driver" OFF)' CMakeLists.txt
      sed -i '/^  if(SDL_OFFSCREEN)$/i \  if(SDL_CHUTNEY)\n    set(SDL_VIDEO_DRIVER_CHUTNEY 1)\n    sdl_glob_sources("\''${SDL3_SOURCE_DIR}/src/video/chutney/*.c")\n    set(HAVE_CHUTNEY TRUE)\n    set(HAVE_SDL_VIDEO TRUE)\n  endif()' CMakeLists.txt
      sed -i '/^#cmakedefine SDL_VIDEO_DRIVER_OFFSCREEN 1/a #cmakedefine SDL_VIDEO_DRIVER_CHUTNEY 1' include/build_config/SDL_build_config.h.cmake
      sed -i '/^extern VideoBootStrap OFFSCREEN_bootstrap;/a extern VideoBootStrap CHUTNEY_bootstrap;' src/video/SDL_sysvideo.h
      sed -i '0,/^#ifdef SDL_VIDEO_DRIVER_KMSDRM$/s//#ifdef SDL_VIDEO_DRIVER_CHUTNEY\n    \&CHUTNEY_bootstrap,\n#endif\n#ifdef SDL_VIDEO_DRIVER_KMSDRM/' src/video/SDL_video.c
      grep -q CHUTNEY_bootstrap src/video/SDL_video.c
      # its renderer (SDL_chutneyrender.c) ahead of the software one
      sed -i '/^    &SW_RenderDriver,$/i #ifdef SDL_VIDEO_DRIVER_CHUTNEY\n    \&CHUTNEY_RenderDriver,\n#endif' src/render/SDL_render.c
      grep -q CHUTNEY_RenderDriver src/render/SDL_render.c
      sed -i '/^extern SDL_RenderDriver SW_RenderDriver;$/a extern SDL_RenderDriver CHUTNEY_RenderDriver;' src/render/SDL_sysrender.h
      grep -q CHUTNEY_RenderDriver src/render/SDL_sysrender.h
      # OSS device probe: libpadsp answers open("/dev/dsp") with its pipe to
      # audioserver, which is not a character device
      sed -i 's|if ((fstat(audio_fd, \&sb) == 0) \&\& (S_ISCHR(sb.st_mode))) {|if (fstat(audio_fd, \&sb) == 0) {|' src/audio/SDL_audiodev.c
      grep -q 'if (fstat(audio_fd, &sb) == 0) {' src/audio/SDL_audiodev.c
      # audioserver reports a fixed 2 x 512-byte buffer whatever SETFRAGMENT
      # asked for, so a device buffer over 1024 bytes never fits and the
      # driver waits forever without writing: wait for what it can hold
      sed -i 's|^        } else if (info.bytes < device->buffer_size) {$|        } else if (info.bytes < SDL_min(device->buffer_size, info.fragstotal * info.fragsize)) {|' src/audio/dsp/SDL_dspaudio.c
      grep -q 'info.bytes < SDL_min(device->buffer_size, info.fragstotal \* info.fragsize)' src/audio/dsp/SDL_dspaudio.c
      # libpadsp hooks open/ioctl, not the open64/__ioctl_time64 that SDL's
      # _FILE_OFFSET_BITS=64 and _TIME_BITS=64 select on 32-bit ARM; the OSS
      # files pass no off_t or time_t to the rest of SDL. The precompiled
      # SDL_internal.h would bring the redirects in ahead of the #undefs.
      for f in src/audio/dsp/SDL_dspaudio.c src/audio/SDL_audiodev.c; do
        sed -i '1i #undef _FILE_OFFSET_BITS\n#undef _TIME_BITS' $f
        head -2 $f | grep -q '^#undef _TIME_BITS$'
      done
      sed -i '/^set_source_files_properties(src\/dynapi\/SDL_dynapi.c PROPERTIES SKIP_PRECOMPILE_HEADERS 1)$/a set_source_files_properties(src/audio/dsp/SDL_dspaudio.c src/audio/SDL_audiodev.c PROPERTIES SKIP_PRECOMPILE_HEADERS 1)' CMakeLists.txt
      grep -q '^set_source_files_properties(src/audio/dsp/SDL_dspaudio.c' CMakeLists.txt
    '';
    buildInputs = (o.buildInputs or []) ++ [ self.libmi self.linuxHeaders self.chutneyDrmHeaders ];   # drm/ uapi and chutney_drm.h for the video driver
    nativeBuildInputs = (o.nativeBuildInputs or []) ++ [ self.buildPackages.patchelf ];
    # nixpkgs puts vulkan-headers/loader in the rpath whatever SDL_VULKAN says;
    # that alone keeps 31 MB of headers in the device closure.
    postFixup = (o.postFixup or "") + ''
      for f in $lib/lib/libSDL3.so*; do
        [ -L "$f" ] && continue
        patchelf --set-rpath "$(patchelf --print-rpath "$f" | tr ':' '\n' | grep -v vulkan | paste -sd:)" "$f"
      done
    '';
    # without X11/Wayland SDL's CMake refuses to configure unless told this is a console build
    cmakeFlags = (o.cmakeFlags or []) ++ [ "-DSDL_UNIX_CONSOLE_BUILD=ON" "-DSDL_CHUTNEY=ON" "-DSDL_VULKAN=OFF" "-DSDL_OSS=ON" ];
    env = (o.env or {}) // { NIX_LDFLAGS = (o.env.NIX_LDFLAGS or "") + " -lmi_sys -lmi_gfx -lmi_common"; };
  });
  libmi = self.callPackage ../libmi {};
  # chutney_drm's ioctl header for its userspace clients, apart from the
  # module so they do not depend on the kernel build.
  chutneyDrmHeaders = self.buildPackages.runCommand "chutney-drm-headers" {} ''
    install -D -m 644 ${../../device/chutney-drm/chutney_drm.h} $out/include/chutney_drm.h
  '';
  # SDL_compat propagates the build machine's pkg-config as a native input; that
  # file alone drags an x86_64 pkg-config and glibc into the device closure.
  SDL_compat = (super.SDL_compat.override { openglSupport = false; }).overrideAttrs (o: {
    propagatedNativeBuildInputs = [];
  });
  # SDL_mixer wants smpeg's dev output, so smpeg stays, minus its GTK and
  # OpenGL players (it still links libX11); fluidsynth goes.
  smpeg = (super.smpeg.override { gtk2 = null; libGLU = null; libGL = null; }).overrideAttrs (o: {
    configureFlags = (o.configureFlags or []) ++ [ "--disable-gtk-player" "--disable-gtktest" "--disable-opengl-player" ];
    buildInputs = (o.buildInputs or []) ++ [ self.xorg.libX11 ];   # its NIX_LDFLAGS carry -lX11; gtk2 used to bring it
  });
  SDL_mixer = super.SDL_mixer.override { enableNativeMidi = false; fluidsynth = null; };
  # SDL_mixer's MOD support: libopenmpt drags mpg123, whose output plugins
  # pull PulseAudio, JACK, glib and systemd onto a device with one ALSA card.
  mpg123 = super.mpg123.override { withPulse = false; withJack = false; withConplay = false; libOnly = true; };
  libopenmpt = super.libopenmpt.override { usePulseAudio = false; };
  SDL_image = super.SDL_image.override { libtiff = null; libwebp = null; libXpm = null; };

  SDL_gfx = super.SDL_gfx.overrideAttrs (oldAttrs: {
    nativeBuildInputs = (oldAttrs.nativeBuildInputs or []) ++ [ 
      self.buildPackages.pkg-config
      self.buildPackages.sdl-config-shim
    ];
    preConfigure = ''
      export SDL_CONFIG=${self.buildPackages.sdl-config-shim}/bin/sdl-config
    '';
  });

  SDL_ttf = super.SDL_ttf.overrideAttrs (oldAttrs: {
    nativeBuildInputs = (oldAttrs.nativeBuildInputs or []) ++ [ 
      self.buildPackages.pkg-config
      self.buildPackages.sdl-config-shim
      self.buildPackages.freetype-config-shim
    ];
    preConfigure = ''
      export SDL_CONFIG=${self.buildPackages.sdl-config-shim}/bin/sdl-config
      export FREETYPE_CONFIG=${self.buildPackages.freetype-config-shim}/bin/freetype-config
    '';
  });
}