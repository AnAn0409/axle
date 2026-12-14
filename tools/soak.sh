#!/usr/bin/env bash
# Axle soak / leak test (Linux, uses /proc). Runs load for DURATION seconds and
# checks: request success, healthz stays running, thread-count stability (no
# thread leak), RSS stability (no memory leak), and prints the /threadz budget.
#
#   tools/soak.sh [duration_sec=60] [svc_port=18080] [admin_port=18081]
#   24h soak:  tools/soak.sh 86400
#
# Build first: cmake --build build (needs ./build/axle_host + ./build/lamps_plugin.so).
set -uo pipefail
cd "$(dirname "$0")/.."

DUR="${1:-60}"; SVC="${2:-18080}"; ADM="${3:-18081}"
BIN="${AXLE_BIN:-./build/axle_host}"
PLUGIN="${AXLE_PLUGIN:-./build/lamps_plugin.so}"
SVC_URL="http://127.0.0.1:${SVC}"; ADM_URL="http://127.0.0.1:${ADM}"

[ -x "$BIN" ] || { echo "error: $BIN not found/executable; build first or set AXLE_BIN"; exit 1; }

# Host mode: fixed axle_host loads the business plugin; config binds the requested ports.
CFG=$(mktemp)
cat > "$CFG" <<EOF
{ "transports": [ { "bind": "127.0.0.1", "port": ${SVC} } ],
  "admin": { "enabled": true, "bind": "127.0.0.1", "port": ${ADM} },
  "plugins": [ "${PLUGIN}" ] }
EOF
"$BIN" "$CFG" >/tmp/axle_soak.log 2>&1 & SRV=$!
trap 'kill "$SRV" 2>/dev/null||true; wait "$SRV" 2>/dev/null||true; rm -f "$CFG"' EXIT
for _ in $(seq 1 100); do curl -s -m1 -H "Authorization: Bearer lamp-secret" "${SVC_URL}/lamps/1" >/dev/null 2>&1 && break; sleep 0.1; done
curl -s -m2 -H "Authorization: Bearer lamp-secret" "${SVC_URL}/lamps/1" >/dev/null || { echo "error: server not up (see /tmp/axle_soak.log)"; exit 1; }

nthreads() { ls "/proc/$SRV/task" 2>/dev/null | wc -l; }
rss()      { awk '/VmRSS/{print $2}' "/proc/$SRV/status" 2>/dev/null; }
BASE_T=$(nthreads); BASE_R=$(rss)
echo "start pid=$SRV threads=$BASE_T rss_kb=$BASE_R duration=${DUR}s"

REQ=0; FAIL=0; HZ_BAD=0; MAX_T=$BASE_T; MAX_R=$BASE_R
END=$((SECONDS + DUR))
while [ "$SECONDS" -lt "$END" ]; do
  for _ in $(seq 1 20); do
    c=$(curl -s -o /dev/null -w '%{http_code}' -m2 -H "Authorization: Bearer lamp-secret" "${SVC_URL}/lamps/1" 2>/dev/null || echo 000)
    REQ=$((REQ + 1)); [ "$c" = 200 ] || FAIL=$((FAIL + 1))
  done
  hz=$(curl -s -m2 "${ADM_URL}/healthz" 2>/dev/null || echo "")
  case "$hz" in *running*) ;; *) HZ_BAD=$((HZ_BAD + 1));; esac
  T=$(nthreads); R=$(rss)
  [ "$T" -gt "$MAX_T" ] && MAX_T=$T
  [ "${R:-0}" -gt "$MAX_R" ] && MAX_R=$R
  sleep 0.2
done
FIN_T=$(nthreads); FIN_R=$(rss)

echo "done req=$REQ fail=$FAIL healthz_bad=$HZ_BAD"
echo "threads base=$BASE_T max=$MAX_T fin=$FIN_T | rss_kb base=$BASE_R max=$MAX_R fin=$FIN_R"
echo "=== /threadz budget ==="; curl -s -m2 "${ADM_URL}/threadz"; echo

RC=0
[ "$FAIL" -gt 0 ]                       && { echo "FAIL: request failures ($FAIL)"; RC=1; }
[ "$HZ_BAD" -gt 0 ]                     && { echo "FAIL: healthz not running ($HZ_BAD samples)"; RC=1; }
[ "$FIN_T" -gt $((BASE_T + 2)) ]        && { echo "FAIL: thread leak ($BASE_T -> $FIN_T)"; RC=1; }
[ "${FIN_R:-0}" -gt $((BASE_R * 2 + 20480)) ] && { echo "FAIL: RSS growth ($BASE_R -> $FIN_R kb)"; RC=1; }
[ "$RC" = 0 ] && echo "soak: PASS" || echo "soak: FAIL"
exit "$RC"
