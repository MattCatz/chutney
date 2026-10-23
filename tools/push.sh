#!/usr/bin/env nix-shell
#!nix-shell -i bash -p cachix

set -euo pipefail

nix-store -qR --include-outputs $(nix-instantiate default.nix -A all) \
  | grep -v '\.drv$' \
  | cachix push chutney
