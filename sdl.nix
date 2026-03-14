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