#!/bin/sh
unset LD_LIBRARY_PATH LD_PRELOAD
exec @exe@ "$@"
