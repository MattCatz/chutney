{ stdenv
, onionSrc
, pkg-config
, SDL
, SDL_image
, SDL_ttf
}:

# Onion's libgamename, which MainUI (onion/miyoo-blobs) links and
# gameNameList dlopens. Apart from onion/ so the blobs can link it.
stdenv.mkDerivation {
  pname = "libgamename";
  version = "3cdfc884";

  src = "${onionSrc}/src";
  dontConfigure = true;
  # config.mk asks pkg-config for SDL's flags whatever it builds
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ SDL SDL_image SDL_ttf ];

  # LIB=/nix/var/empty: config.mk's -Wl,-rpath=$(LIB) would name the FAT
  buildPhase = ''
    runHook preBuild
    make -C libgamename PLATFORM=miyoomini LIB=/nix/var/empty
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -D -t $out/lib libgamename/libgamename.so
    runHook postInstall
  '';
}
