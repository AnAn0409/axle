#!/usr/bin/env bash
# SDK consume verification: build the SDK tarball, extract it, then prove a downstream user can
# (1) compile the interface definition demo + run axle_host + curl, and (2) scaffold a new service + build +
# ctest + curl + zero-maintenance rebuild. Runs on Linux CI.
set -euo pipefail
cd "$(dirname "$0")/../.."

VER=0.0.0-ci
ROOT="axle-sdk-${VER}-linux-x86_64"
echo "== package SDK =="
bash tools/package_sdk.sh "$VER" linux-x86_64

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
tar xzf "${ROOT}.tar.gz" -C "$WORK"
SDK="$WORK/$ROOT"

echo "== 1. contract demo compile + host curl =="
( cd "$SDK/template/lamps_service" && cmake -S . -B build -G Ninja && cmake --build build --target lamps_plugin )
cat > "$WORK/axle.json" <<EOF
{ "transports":[{"bind":"127.0.0.1","port":18090}], "admin":{"enabled":false},
  "plugins":["$SDK/template/lamps_service/build/lamps_plugin.so"] }
EOF
"$SDK/bin/axle_host" --config "$WORK/axle.json" & HOST=$!
sleep 1
curl -sf -m3 -H "Authorization: Bearer lamp-secret" http://127.0.0.1:18090/lamps/1 | grep -q brightness
echo "contract demo host curl: OK"
kill "$HOST" 2>/dev/null || true; wait "$HOST" 2>/dev/null || true

echo "== 2. scaffold new service + build + ctest + curl + zero-maintenance =="
bash "$SDK/tools/new_service.sh" demo 18092 "$WORK/svcs"
( cd "$WORK/svcs/demo" && cmake -S . -B build -G Ninja -Daxle_DIR="$SDK/lib/cmake/axle" && cmake --build build )
( cd "$WORK/svcs/demo/build" && ctest --output-on-failure )
( cd "$WORK/svcs/demo" && exec "$SDK/bin/axle_host" --config axle.json ) & HPID=$!
sleep 1
code=$(curl -s -o /dev/null -w "%{http_code}" -m3 http://127.0.0.1:18092/demo)
[ "$code" = "501" ] || { echo "FAIL: scaffold stub expected 501, got $code"; exit 1; }
echo "scaffold host curl (501 stub): OK"
kill "$HPID" 2>/dev/null || true; wait "$HPID" 2>/dev/null || true
# zero-maintenance: add a new .cpp, rebuild WITHOUT editing CMakeLists
printf 'namespace demo { int marker() { return 1; } }\n' > "$WORK/svcs/demo/marker.cpp"
( cd "$WORK/svcs/demo" && cmake --build build )
grep -q marker "$WORK/svcs/demo/CMakeLists.txt" && { echo "FAIL: CMakeLists was edited"; exit 1; }
echo "scaffold zero-maintenance rebuild: OK"

echo "sdk-consume: PASS"
