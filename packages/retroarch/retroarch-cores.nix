# nixpkgs' core builder wants a retroarch only for a bin/retroarch-<core>
# wrapper and meta.platforms; its default (retroarch-bare) drags Qt into the
# cross build, so it gets ours.
{ lib, callPackage, path, bc, expat, liblcf, retroarch }:

let
  libretroDir = "${path}/pkgs/applications/emulators/libretro";
  mkLibretroCore = args: callPackage "${libretroDir}/mkLibretroCore.nix" (args // { retroarch-bare = retroarch; });

  # The targets' -Ofast/-O3 become -O2; `upstreamOpt` keeps a target's own
  # optimization level. Cores with no tuned Cortex-A7 target build as `unix`,
  # which the cross compiler's defaults tune all the same.
  coreTarget = { platform ? "classic_armv7_a7", target ? null, makeFlags ? [], tools ? {}, patches ? [], upstreamOpt ? false, ... }: args: mkLibretroCore (args // {
    patches = (args.patches or []) ++ patches;
    makeFlags = (args.makeFlags or []) ++ [ "platform=${platform}" ] ++ lib.optional (target != null) "TARGET=${target}" ++ makeFlags;
    # the targets check the gcc version with bc
    extraNativeBuildInputs = (args.extraNativeBuildInputs or []) ++ [ bc ];
    # nixpkgs' postPatch/preBuild may lack a trailing newline
    postPatch = (args.postPatch or "") + lib.optionalString (!upstreamOpt) ''

      { grep -rlE --include='[Mm]akefile*' --include='*.mk' -- '-Ofast|-O3' . || true; } | xargs -r sed -i -E 's/-Ofast|-O3/-O2/g'
    '';
    preBuild = (args.preBuild or "") + ''

      makeFlagsArray+=(${lib.concatStringsSep " " (lib.mapAttrsToList (k: v: ''"${k}=${v}"'')
        ({ CC = "$CC"; CXX = "$CXX"; AR = "$AR"; } // tools))})
    '';
  });

  core = file: opts: callPackage "${libretroDir}/cores/${file}.nix" (
    builtins.removeAttrs opts [ "platform" "target" "makeFlags" "tools" "patches" "upstreamOpt" ] // { mkLibretroCore = coreTarget opts; });
in
{
  "2048"              = core "twenty-fortyeight" {};
  "81"                = core "eightyone" {};
  atari800            = core "atari800" {};
  bluemsx             = core "bluemsx" {};
  dosbox_pure         = core "dosbox-pure" { platform = "unix"; };
  easyrpg             = core "easyrpg" {
    platform = "unix";
    # nixpkgs' liblcf propagates icu-dev from its only output, which puts ICU
    # and icu-config's build-machine bash, coreutils and glibc in the store;
    # without ICU it detects encodings with glibc's iconv
    liblcf = liblcf.overrideAttrs (o: {
      configureFlags = (o.configureFlags or []) ++ [ "--disable-icu" ];
      propagatedBuildInputs = [ expat ];
    });
  };
  fbalpha2012         = core "fbalpha2012" {};
  fbneo               = core "fbneo" {};
  fceumm              = core "fceumm" {};
  fmsx                = core "fmsx" {};
  freeintv            = core "freeintv" {};
  fuse                = core "fuse" {};
  gambatte            = core "gambatte" {};
  genesis_plus_gx     = core "genesis-plus-gx" { platform = "unix"; };
  gpsp                = core "gpsp" {
    platform = "miyoomini";
    target = "gpsp_libretro.so";   # the target names it gpsp_plus_libretro.so
    upstreamOpt = true;            # -Ofast: the scanline renderers are its hot loops
    patches = [
      ./gpsp-mmap.patch
      ./gpsp-smc-invalidate.patch  # a write into RAM code kills only the blocks it hits
      ./gpsp-obj-priority.patch    # the hardware's OBJ-to-OBJ priority (Golden Sun's carpet)
    ];
  };
  gw                  = core "gw" {};
  handy               = core "handy" {};
  hatari              = core "hatari" {};
  mame2000            = core "mame2000" {};
  mame2003_plus       = core "mame2003-plus" {};
  mednafen_gba        = core "beetle-gba" {};
  mednafen_lynx       = core "beetle-lynx" {};
  mednafen_ngp        = core "beetle-ngp" {};
  mednafen_pce        = core "beetle-pce" {};
  mednafen_pce_fast   = core "beetle-pce-fast" {};
  mednafen_pcfx       = core "beetle-pcfx" { platform = "unix"; };
  mednafen_supafaust  = core "beetle-supafaust" {};
  mednafen_supergrafx = core "beetle-supergrafx" {};
  mednafen_vb         = core "beetle-vb" {};
  mednafen_wswan      = core "beetle-wswan" {};
  meteor              = core "meteor" { platform = "unix"; };
  mgba                = core "mgba" {};
  mrboom              = core "mrboom" {};
  neocd               = core "neocd" { platform = "unix"; };
  nestopia            = core "nestopia" {};
  np2kai              = core "np2kai" {};
  nxengine            = core "nxengine" { platform = "unix"; };
  o2em                = core "o2em" {};
  opera               = core "opera" {};
  pcsx_rearmed        = core "pcsx-rearmed" {};
  picodrive           = core "picodrive" {};
  prboom              = core "prboom" {};
  prosystem           = core "prosystem" {};
  puae                = core "puae" {};
  scummvm             = core "scummvm" {
    platform = "miyoomini";
    # the target names /usr/bin tools; its rules call $(AR) $@ <objects>
    tools = { AR = "$AR cru"; LD = "$CXX"; RANLIB = "$RANLIB"; };
  };
  snes9x              = core "snes9x" {};
  snes9x2002          = core "snes9x2002" {};
  snes9x2005          = core "snes9x2005" {};
  snes9x2005_plus     = core "snes9x2005" { withBlarggAPU = true; };
  snes9x2010          = core "snes9x2010" {};
  stella2014          = core "stella2014" {};
  tgbdual             = core "tgbdual" {};
  tic80               = core "tic80" { platform = "unix"; };
  vbam                = core "vba-m" {};
  vba_next            = core "vba-next" {};
  vecx                = core "vecx" { makeFlags = [ "HAS_GPU=0" ]; };
  vice_x64            = core "vice" { type = "x64"; };
  vice_xvic           = core "vice" { type = "xvic"; };
  virtualjaguar       = core "virtualjaguar" {};
}
