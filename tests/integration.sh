#!/bin/sh
# Integration tests: drive the real btree program with a Python reference
# model, across restarts and simulated crashes.
# Usage: tests/integration.sh ./btree [wrapper...]
set -u
APP=$1
shift
case "$APP" in
    /*) ;;
    *) APP="$(pwd)/$APP" ;;
esac
HERE=$(cd "$(dirname "$0")" && pwd)
exec python3 "$HERE/integration.py" "$APP" "$@"
