#!/bin/sh
unset LD_LIBRARY_PATH LD_PRELOAD
export NIX_SSL_CERT_FILE=@certs@
exec @exe@ "$@"
