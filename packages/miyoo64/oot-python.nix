{ lib, python3Packages, rustPlatform }:

# The decomp's setup tools that nixpkgs lacks (port/requirements.txt).
let
  inherit (python3Packages) buildPythonPackage fetchPypi setuptools;
  maturin = { pname, version, hash, cargoHash }: buildPythonPackage rec {
    inherit pname version;
    pyproject = true;
    src = fetchPypi { inherit pname version hash; };
    cargoDeps = rustPlatform.fetchCargoVendor { inherit pname version src; hash = cargoHash; };
    nativeBuildInputs = [ rustPlatform.cargoSetupHook rustPlatform.maturinBuildHook ];
    pythonImportsCheck = [ pname ];
    # their pyo3 asks for abi3 with no floor, which this maturin refuses; the
    # flag replaces pyproject.toml's features, so those are repeated
    maturinBuildFlags = [ "--features" "pyo3/abi3-py39,pyo3/extension-module,python_bindings" ];
  };
in
{
  crunch64 = maturin {
    pname = "crunch64";
    version = "0.6.2";
    hash = "sha256-zMrtEtYRc8F96WMMUfWCXGe+Fx/7ptcUhS1rZp9nphE=";
    cargoHash = "sha256-mI6ydUTrfyO6xOdhMAaKyWS6OIp0OuZdkP4BzvcFRJE=";
  };
  ipl3checksum = maturin {
    pname = "ipl3checksum";
    version = "1.3.1";
    hash = "sha256-+i1olk0BmUWpyUWDL9xY+a/r0l/JWs0IlsvI1tHna3w=";
    cargoHash = "sha256-qCDvV/G6VfCMwT9xF1ElPLQ864NupPgRkioirq4vFD8=";
  };
  pygfxd = buildPythonPackage rec {
    pname = "pygfxd";
    version = "1.0.5";
    pyproject = true;
    src = fetchPypi { inherit pname version; hash = "sha256-sx9fhi3MwuD6pgXMFs1joi/rMkTAeiBjA3Qh/NP2cUU="; };
    build-system = [ setuptools ];
    pythonImportsCheck = [ pname ];
  };
}
