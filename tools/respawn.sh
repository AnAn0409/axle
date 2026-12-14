#!/usr/bin/env bash
# Crash-respawn wrapper with exponential backoff. For bare processes
# without a supervisor; under systemd use Restart=on-failure instead.
#   tools/respawn.sh <binary> [args...]
set -uo pipefail
[ $# -ge 1 ] || { echo "usage: respawn.sh <binary> [args...]"; exit 1; }
BIN="$1"; shift
BACKOFF=1
while true; do
  "$BIN" "$@"
  RC=$?
  echo "[respawn] $BIN exited rc=$RC; restarting in ${BACKOFF}s" >&2
  sleep "$BACKOFF"
  if [ "$BACKOFF" -lt 60 ]; then BACKOFF=$((BACKOFF * 2)); else BACKOFF=60; fi
done
