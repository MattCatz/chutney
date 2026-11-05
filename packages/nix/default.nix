{ lib, runCommand, writeText, nix, curlMinimal, libarchive, libblake3, libgit2, cacert }:

# nix, nix-store and nix-env keep their names: nix picks the command from
# argv[0].
let
  # Every library nix links is loaded and relocated at each start, used or
  # not, so the unit's nix links only what substitution needs.
  nixUnit = nix.override {
    withAWS = false;
    withLibseccomp = false;
    curl = curlMinimal.override { gssSupport = false; scpSupport = false; };
    libarchive = libarchive.override { xarSupport = false; };
    libblake3 = libblake3.override { useTBB = false; };
    libgit2 = libgit2.overrideAttrs (old: {
      cmakeFlags = map (f: {
        "-DREGEX_BACKEND=pcre2" = "-DREGEX_BACKEND=builtin";
        "-DUSE_SSH=ON" = "-DUSE_SSH=OFF";
      }.${f} or f) old.cmakeFlags;
      buildInputs = lib.filter (p: !lib.elem (p.pname or "") [ "libssh2" "pcre2" ]) old.buildInputs;
    });
  };

  # Must match the overlay device/rootfs/services.nix mounts: Nix checks its
  # lowerdir and upperdir against these before use. max-jobs = 0: a path
  # nothing can substitute is an error, not a gcc build.
  lowerStore = "local?real=/nix/.rootfs&state=/nix/var/rootfs&read-only=true";
  conf = writeText "nix.conf" ''
    experimental-features = nix-command local-overlay-store read-only-local-store
    store = local-overlay://?state=/mnt/store/var/nix&upper-layer=/mnt/store/store&lower-store=${lib.escapeURL lowerStore}
    max-jobs = 0
    build-users-group =
    sandbox = false
  '';
in
runCommand "nix-unit" {} ''
  mkdir -p $out/bin $out/etc/nix
  cp ${conf} $out/etc/nix/nix.conf
  for p in nix nix-store nix-env; do
    substitute ${./wrapper.sh} $out/bin/$p \
      --subst-var-by exe ${nixUnit}/bin/$p \
      --subst-var-by certs ${cacert}/etc/ssl/certs/ca-bundle.crt \
      --subst-var-by confdir $out/etc/nix
    chmod 755 $out/bin/$p
  done
''
