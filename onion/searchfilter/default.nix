{ lib
, stdenv
, src     # OnionUI/SearchFilter, with its submodules
, SDL
, SDL_image
, SDL_ttf
, sqlite
, jsoncpp
, zlib
}:

# Onion's third-party/SearchFilter: search (the Search app), filter (the game
# list options' `filter refresh`) and tools (keymon's `tools favfix`, the
# Search app's `tools recents`). Its resources are its own
# (share/chutney/res) and it links the store's sqlite and jsoncpp in place of
# its bundled ones (jsoncpp 1.9.5's amalgamation, compiled into each program); MainUI reads the result lists it writes with its own sqlite 3.30.1,
# which reads a plain table from either. The Search app's launcher cds to
# .tmp_update first, so its relative active_search and config/ paths land in
# the card's sysdir.
stdenv.mkDerivation {
  pname = "searchfilter";
  version = "1.4";
  inherit src;

  patches = [ ./state-backup.patch ];

  buildInputs = [ SDL SDL_image SDL_ttf sqlite jsoncpp zlib ];
  # SDL_image.h and SDL_ttf.h include "SDL.h"; its Makefiles add no -I for it
  env.NIX_CFLAGS_COMPILE = "-I${lib.getDev SDL}/include/SDL";

  postPatch = ''
    rm -rf lib include/json include/jsoncpp.cpp   # its prebuilt libsqlite3, its jsoncpp
    sed -i 's# \.\./\.\./include/jsoncpp\.cpp##; s#-lsqlite3#& -ljsoncpp#; s#-lm$#& -ljsoncpp#' src/{search,filter,tools}/Makefile
    find src -name '*.[ch]pp' -exec sed -E -i \
      -e "s#\"(/mnt/SDCARD/\.tmp_update/)?res/#\"$out/share/chutney/res/#g" \
      -e 's#<sqlite3/sqlite3\.h>#<sqlite3.h>#' {} +
    if grep -rnE '"res/|\.tmp_update/res|sqlite3/sqlite3' --include='*.[ch]pp' src; then
      echo "card resource paths left (above)"; exit 1
    fi
  '';

  buildPhase = ''
    runHook preBuild
    for t in search filter tools; do
      make -C src/$t CROSS_COMPILE=${stdenv.cc.targetPrefix} BUILD_DIR=. VERSION=$version PLATFORM=miyoomini
    done
    runHook postBuild
  '';

  # As the applets: the binary keeps its name under libexec, the wrapper
  # drops Miyoo's LD_LIBRARY_PATH.
  installPhase = ''
    runHook preInstall
    mkdir -p $out/bin $out/share/chutney/res
    for t in search filter tools; do
      install -D src/$t/$t $out/libexec/onion/$t
      substitute ${../store-wrapper.sh} $out/bin/$t --subst-var-by exe $out/libexec/onion/$t
      chmod 755 $out/bin/$t
    done
    cp -r src/static/build/.tmp_update/res/. $out/share/chutney/res/
    runHook postInstall
  '';
}
