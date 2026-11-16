{ lib, stdenv, fetchFromGitHub, cmake, pkg-config, SDL2 }:

# OpenCrossing: the Animal Crossing (GameCube) decomp as a native program.
# The unit has no GPU, so soft/ supplies the gl* names as a software rasteriser.
stdenv.mkDerivation {
  pname = "opencrossing";
  version = "62428b9";

  src = fetchFromGitHub {
    owner = "TechProGabe";
    repo = "OpenCrossing-Anbernic";
    rev = "62428b9aa4983d6c4743ac9c2d1d005a2e4d26ed";
    sha256 = "0ij6aafxkdsnp8yfyy9cg52jgxghsdp0azy8fad82dhc1cp9n4ml";
  };

  patches = [
    ./soft-renderer.patch
    # memory the game reserves costs only the pages it uses
    ./lazy-zero.patch
    # the frame pacing's wait is exact where a sleep rounds up to a 10 ms tick
    ./pacing.patch
    # AC_DISC names the disc image (covers' GC platform)
    ./disc-path.patch
    # Menu pauses the game and its sound under a Resume / Quit game sheet
    ./menu-pause.patch
    # GX draws reach the rasteriser without passing through the gl* names
    ./gx-direct.patch
    # out-of-bounds accesses and a missing return in the decomp, found with UBSan
    ./decomp-fixes.patch
    # the game's own code at -O2 with LTO; upstream leaves it unoptimised
    ./optimise.patch
  ];
  postPatch = ''
    cp -r ${./soft} pc/soft
    chmod -R u+w pc/soft
  '';

  nativeBuildInputs = [ cmake pkg-config ];
  buildInputs = [ SDL2 ];

  cmakeDir = "../pc";
  cmakeFlags = [ "-DPC_SOFT=ON" ];
  # the decomp's flags are the CMake file's own, per source file
  hardeningDisable = [ "all" ];

  installPhase = ''
    runHook preInstall
    install -D -m 755 bin/AnimalCrossing $out/libexec/opencrossing/AnimalCrossing

    mkdir -p $out/share/chutney/launch/App/AnimalCrossing
    substitute ${./launch.sh} $out/share/chutney/launch/App/AnimalCrossing/launch.sh \
      --subst-var-by exe $out/libexec/opencrossing/AnimalCrossing
    chmod 755 $out/share/chutney/launch/App/AnimalCrossing/launch.sh
    substitute ${./launch-disc.sh} $out/libexec/opencrossing/launch-disc \
      --subst-var-by exe $out/libexec/opencrossing/AnimalCrossing
    chmod 755 $out/libexec/opencrossing/launch-disc

    # the card folder MainUI lists
    install -D -m 644 ${./config.json} $out/share/chutney/apps/App/AnimalCrossing/config.json
    runHook postInstall
  '';

  meta.platforms = lib.platforms.linux;
}
