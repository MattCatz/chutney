{ runCommand, nix, cacert }:

# Nix on the unit, to measure what substituting from the binary cache costs
# there. The wrapper drops Miyoo's LD_LIBRARY_PATH (onion/store-wrapper.sh)
# and hands TLS cacert's bundle: the unit has none where Nix looks.
# nix-store keeps its name: nix picks the command from argv[0].
runCommand "nix-unit" {} ''
  mkdir -p $out/bin
  for p in nix nix-store; do
    substitute ${./wrapper.sh} $out/bin/$p \
      --subst-var-by exe ${nix}/bin/$p \
      --subst-var-by certs ${cacert}/etc/ssl/certs/ca-bundle.crt
    chmod 755 $out/bin/$p
  done
''
