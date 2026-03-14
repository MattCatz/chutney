{ lib,
  stdenv,
  onionSrc,
  cjson,
  gcc,
  gnumake,
  libpng,
  libjpeg,
  sqlite,
  SDL,
  SDL_image,
  SDL_ttf,
  SDL_gfx,
  SDL_mixer,
  pkg-config,
  zlib,
  libmi,
}:

let
  version = "3cdfc88407c23687b858a384e16853157bce4dda";

  libs = [
    { name = "libgamename"; }
    { name = "kbinput"; }
  ];
  
  builtLibs = builtins.listToAttrs (map buildLibEntry libs);
  
  apps = [
    { name = "axp"; }
    { name = "batmon"; deps = [ sqlite ]; }
    { name = "batteryMonitorUI"; deps = [ sqlite ]; srcDeps = [ "batmon" ]; }
    { name = "bootScreen"; }
    { name = "chargingState"; }
    { name = "clock"; deps = [ libmi ]; }
    { name = "cpuclock"; }
    { name = "detectKey"; }
    { name = "easter"; deps = [ SDL_mixer ]; }
    { name = "gameNameList"; deps = [ sqlite ]; srcDeps = [ "libgamename" ]; }
    { name = "gameSwitcher"; deps = [ libpng sqlite ]; srcDeps = [ "playActivity" ]; }
    { name = "infoPanel"; }
    { name = "installUI"; }
    { name = "jpg2png"; deps = [ libmi libjpeg libpng ]; }
    { name = "keymon"; deps = [ libpng ]; srcDeps = [ "tweaks" ]; }
    { name = "mainUiBatPerc"; deps = [ libpng zlib ]; }
    { name = "packageManager"; }
    { name = "pippi"; }
    { name = "playActivity"; deps = [ sqlite ]; }
    { name = "playActivityUI"; deps = [ sqlite ]; srcDeps = [ "playActivity" ]; }
    { name = "pngScale"; deps = [ libmi libpng ]; }
    { name = "pressMenu2Kill"; }
    { name = "prompt"; deps = [ SDL_mixer ]; }
    { name = "randomGamePicker"; deps = [ sqlite ]; }
    { name = "read_uuid"; deps = [ libmi ]; }
    { name = "renameRom"; deps = [ sqlite ]; }
    { name = "sendkeys"; }
    { name = "sendUDP"; }
    { name = "setState"; }
    { name = "themeSwitcher"; }
    { name = "tree"; }
    { name = "tweaks"; deps = [ SDL_mixer builtLibs.kbinput ]; }
  ];
  
  buildApplet = app :
    let
      deps = app.deps or [];
      srcDeps = app.srcDeps or [];
      srcPath = toString "${onionSrc}/src";
      allowedDirs = [ app.name "common" ] ++ srcDeps;
      appSrc = builtins.path {
        name = "${app.name}-source";
        path = srcPath;
        filter = path: _type:
          let top = builtins.head (lib.splitString "/" (lib.removePrefix (srcPath + "/") path));
          in builtins.elem top allowedDirs;
      };
    in stdenv.mkDerivation {
      pname = app.name;
      inherit version;

      src = appSrc;

      nativeBuildInputs = [ gcc gnumake pkg-config ];
      buildInputs = [ SDL SDL_image SDL_ttf SDL_gfx cjson ] ++ deps;

      buildPhase = ''
        cd ${app.name}/
        make
      '';

      installPhase = ''
        install -D -t $out/lib/ *.so || true
        install -D -t $out/lib/ *.a || true
        install -D -t $out/bin/ ${app.name} || true
      '';
    };
  
  buildLibEntry = lib: {
    name = lib.name;
    value = buildApplet lib;
  };
in
  builtins.attrValues builtLibs ++ builtins.map buildApplet apps