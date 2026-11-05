#!/bin/sh
unset LD_LIBRARY_PATH LD_PRELOAD
export NIX_SSL_CERT_FILE=@certs@
export NIX_CONF_DIR=@confdir@
# root's home is on the read-only rootfs
export XDG_CACHE_HOME="${XDG_CACHE_HOME:-/tmp/.cache}"
exec @exe@ "$@"
