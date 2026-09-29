#!/bin/bash
# Run a Kingpin dedicated server. Arguments are passed to the engine, so:
#   ./run-server.sh +exec server.cfg
#   ./run-server.sh +set maxclients 8 +map kpdm1
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./kingpin.x86 +set dedicated 1 "$@"
