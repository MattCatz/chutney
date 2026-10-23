{ buildEnv
, execline
, s6
, s6-rc
}:

# nixpkgs builds these with --enable-absolute-paths, so the tools exec each
# other by store path.
#
# A service database compiled at build time needs buildPackages.s6-rc:
# nixpkgs patches that s6-rc-compile to write the target's store paths, not
# the build machine's, into the database.
buildEnv {
  name = "s6-tools";
  paths = [ execline s6 s6-rc ];
}
