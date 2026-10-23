{ lib, stdenv, fetchFromGitHub, cmake, ninja, zlib }:

# Pinned to the commit miyoo64's mario-kart-64 has as its submodule. Built
# without the ROM, so it is safe in any cache.
let
  libgfxd = fetchFromGitHub {
    owner = "glankk"; repo = "libgfxd";
    rev = "96fd3b849f38b3a7c7b7f3ff03c5921d328e6cdf";
    hash = "sha256-dedZuV0BxU6goT+rPvrofYqTz9pTA/f6eQcsvpDWdvQ=";
  };
  yaml-cpp = fetchFromGitHub {
    owner = "jbeder"; repo = "yaml-cpp";
    rev = "2f86d13775d119edbb69af52e5f566fd65c6953b";
    hash = "sha256-GtUTbEaRR3+GfVkt3t8EsqBHVffVKOl8urtQTaHozIo=";
  };
  spdlog = fetchFromGitHub {
    owner = "gabime"; repo = "spdlog";
    rev = "7e635fca68d014934b4af8a1cf874f63989352b7";
    hash = "sha256-cxTaOuLXHRU8xMz9gluYz0a93O0ez2xOxbloyc1m1ns=";
  };
  tinyxml2 = fetchFromGitHub {
    owner = "leethomason"; repo = "tinyxml2";
    rev = "10.0.0";
    hash = "sha256-9xrpPFMxkAecg3hMHzzThuy0iDt970Iqhxs57Od+g2g=";
  };
in
stdenv.mkDerivation {
  pname = "torch";
  version = "c9c21627";

  src = fetchFromGitHub {
    owner = "HarbourMasters"; repo = "torch";
    rev = "c9c21627b3a43969e4ecac2bbbe0dbc05a9f75d7";
    hash = "sha256-hsfx68IHd91PLArmHJiKBZjCvkiVPiUiO8EMD4LNg1Q=";
  };

  nativeBuildInputs = [ cmake ninja ];
  buildInputs = [ zlib ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"
    "-DFETCHCONTENT_SOURCE_DIR_LIBGFXD=${libgfxd}"
    "-DFETCHCONTENT_SOURCE_DIR_YAML-CPP=${yaml-cpp}"
    "-DFETCHCONTENT_SOURCE_DIR_SPDLOG=${spdlog}"
    "-DFETCHCONTENT_SOURCE_DIR_TINYXML2=${tinyxml2}"
  ];
  # the bundled spdlog's fmt fails consteval format checks on newer compilers
  env.NIX_CFLAGS_COMPILE = "-DFMT_CONSTEVAL=";

  installPhase = ''
    runHook preInstall
    install -D -m 755 torch $out/bin/torch
    runHook postInstall
  '';
}
