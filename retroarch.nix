{ lib
, stdenv
, fetchFromGitHub
, pkg-config
, makeWrapper
, python3
, which
, SDL
, freetype
, libmi
}:

stdenv.mkDerivation rec {
  pname = "retroarch-patch";
  version = "unstable-2024-01-02";

  src = fetchFromGitHub {
    owner = "OnionUI";
    repo = "RetroArch-patch";
    rev = "177544cea308dd89be63b688b72cca00190a87ee";
    sha256 = "sha256-ClO18JM0512jccku6kd/QapV5yH3NgjRzxwlwiSOa+g=";
    fetchSubmodules = true;
  };

  nativeBuildInputs = [
    pkg-config
    makeWrapper
    python3
    which
  ];

  buildInputs = [
    SDL
    freetype
    libmi
  ];

  postPatch = ''
    substituteInPlace src/Makefile.miyoomini \
        --replace 'CC		= $(TOOLCHAIN_DIR)/bin/arm-linux-gnueabihf-gcc' 'CC ?= deadbeef'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'CXX		= $(TOOLCHAIN_DIR)/bin/arm-linux-gnueabihf-g++' 'CXX ?= deadbeef'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'STRIP	= $(TOOLCHAIN_DIR)/bin/arm-linux-gnueabihf-strip' 'STRIP ?= deadbeef'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'SDL_DINGUX_CFLAGS := $(shell $(SDL_CONFIG) --cflags)' 'SDL_DINGUX_CFLAGS := $(shell $$PKG_CONFIG --cflags sdl)'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'SDL_DINGUX_LIBS := $(shell $(SDL_CONFIG) --libs)' 'SDL_DINGUX_LIBS := $(shell $$PKG_CONFIG --libs sdl)'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'FREETYPE_CFLAGS := $(shell $(FREETYPE_CONFIG) --cflags)' 'FREETYPE_CFLAGS := $(shell $$PKG_CONFIG --libs freetype2)'

    substituteInPlace src/Makefile.miyoomini \
        --replace 'FREETYPE_LIBS := $(shell $(FREETYPE_CONFIG) --libs)' 'FREETYPE_LIBS := $(shell $$PKG_CONFIG --libs freetype2)'
  '';

  buildPhase = ''
    runHook preBuild
    make build
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out/bin
    cp -r bin/* $out/bin/
    runHook postInstall
  '';

  meta = with lib; {
    description = "RetroArch Patch Management and Build System";
    homepage = "https://github.com/OnionUI/RetroArch-patch";
    license = licenses.gpl3Plus;
    maintainers = [ ];
    platforms = platforms.linux;
  };
}