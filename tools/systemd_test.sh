#!/usr/bin/env bash
# Axle systemd integration test. Verifies: READY notification
# -> active; watchdog feed; induced executor stall -> watchdog stops feeding ->
# systemd restarts (NRestarts >= 1); clean stop.
#
#   tools/systemd_test.sh [BIN] [PLUGIN.so]
# Host mode: defaults to axle_host + the stall_plugin fixture (provides /stall). The fixed
# host binary auto-wires systemd notify/watchdog when NOTIFY_SOCKET is set.
#
# Scope: default = systemd --user (needs a running user session: Ubuntu desktop/VM,
# WSL2 with systemd). Set AXLE_SYSTEMD_SYSTEM=1 for system scope via sudo (CI runners
# have systemd as PID1 but no user session).
#
# Build first: cmake --build build  (needs axle_host + stall_plugin).
set -uo pipefail
cd "$(dirname "$0")/.."
BIN="${1:-$(pwd)/build/axle_host}"
PLUGIN="${2:-$(pwd)/build/stall_plugin.so}"
[ -x "$BIN" ] || { echo "error: $BIN not found; build first"; exit 1; }
command -v systemctl >/dev/null || { echo "error: systemctl not available (need systemd)"; exit 1; }

if [ "${AXLE_SYSTEMD_SYSTEM:-0}" = "1" ]; then SC="sudo"; U=""; else SC=""; U="--user"; fi

UNIT="axle-itest-$$"
PORT=$((18080 + ($$ % 1000)))   # unique port to allow parallel runs
CFG=$(mktemp)
PLUGINS_JSON=""
[ -n "$PLUGIN" ] && PLUGINS_JSON=", \"plugins\": [\"$PLUGIN\"]"
cat > "$CFG" <<EOF
{ "transports": [ { "bind": "127.0.0.1", "port": ${PORT} } ], "admin": { "enabled": false }, "lifecycle": { "stall_threshold_ms": 3000 }${PLUGINS_JSON} }
EOF
cleanup() { $SC systemctl $U stop "$UNIT" 2>/dev/null||true; $SC systemctl $U reset-failed "$UNIT" 2>/dev/null||true; rm -f "$CFG"; }
trap cleanup EXIT

echo "== start transient notify service (WatchdogSec=4, Restart=on-failure, port=$PORT) =="
$SC systemd-run $U --unit="$UNIT" \
  -p Type=notify -p WatchdogSec=4 -p Restart=on-failure -p RestartSec=1 \
  "$BIN" "$CFG" || { echo "FAIL: systemd-run (is a systemd session running?)"; exit 1; }

sleep 2
echo "== expect active (READY received) =="
$SC systemctl $U is-active "$UNIT" || { echo "FAIL: not active after READY"; exit 1; }

echo "== induce executor stall via /stall =="
curl -s -m3 "http://127.0.0.1:${PORT}/stall" || true

echo "== wait for watchdog timeout + restart (stall_threshold 3s, WatchdogSec 4s) =="
sleep 12
N=$($SC systemctl $U show "$UNIT" -p NRestarts --value)
echo "NRestarts=$N"
if [ "${N:-0}" -ge 1 ]; then echo "restart-on-stall: PASS"; else echo "FAIL: no restart on stall"; exit 1; fi

echo "== expect active again after restart =="
$SC systemctl $U is-active "$UNIT" || { echo "FAIL: not active after restart"; exit 1; }

echo "== clean stop (SIGTERM -> STOPPING + bounded drain) =="
$SC systemctl $U stop "$UNIT"
echo "systemd_test: PASS"
