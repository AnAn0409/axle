#!/usr/bin/env bash
# axle-gen verification: generate -> compile against the build tree -> 501 stub serves ->
# $ref resolution -> context injection -> extend hook -> --check / drift / emit-missing ->
# input-validation rejections. Runs on Linux CI after the framework builds.
set -euo pipefail
cd "$(dirname "$0")/../.."
BUILD="${BUILD:-build}"
CXX="${CXX:-g++}"
PY="${PYTHON:-python3}"
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
CONTRACT=tests/fixtures/jobs.openapi.json
INC="-I include -I third_party/nlohmann-json/single_include"

echo "== generate (--init) =="
"$PY" tools/axle_gen.py "$CONTRACT" --name jobs --out "$WORK" --init
grep -q "User owner" "$WORK/include/jobs_dto.gen.h" || { echo "FAIL: \$ref not resolved to User"; exit 1; }
grep -q "struct JobsStore" "$WORK/include/jobs_store.h" || { echo "FAIL: missing shared store"; exit 1; }
grep -q "class JobsProcessor" "$WORK/include/jobs_processor.h" || { echo "FAIL: missing processor"; exit 1; }
echo "\$ref + context + per-command processor: OK"

echo "== compile + extend hook, 501 stub =="
cat > "$WORK/main.cpp" <<'EOF'
#include "axle/axle.h"
#include "jobs_routes.gen.h"
int main() {
  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = 18094; cfg.admin_enabled = false;
  axle::Server srv(cfg);
  register_jobs_routes_gen(srv, nlohmann::json::object());
  srv.run();
}
EOF
"$CXX" -std=c++17 $INC -I "$WORK/include" "$WORK"/src/*.cpp "$WORK/main.cpp" \
  "$BUILD/libaxle.a" -lpthread -o "$WORK/svc"
"$WORK/svc" & PID=$!; sleep 1
code=$(curl -s -o /dev/null -w "%{http_code}" -m3 http://127.0.0.1:18094/jobs)
kill "$PID" 2>/dev/null || true; wait "$PID" 2>/dev/null || true
[ "$code" = "501" ] || { echo "FAIL: stub expected 501, got $code"; exit 1; }
echo "501 stub: OK"

echo "== --check up-to-date =="
"$PY" tools/axle_gen.py "$CONTRACT" --name jobs --out "$WORK" --check

echo "== drift detected + emit-missing =="
"$PY" - "$CONTRACT" "$WORK/c2.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
d["paths"]["/extra"] = {"get": {"operationId": "extra", "x-axle-kind": "sync",
                                "responses": {"200": {"description": "ok"}}}}
json.dump(d, open(sys.argv[2], "w"))
EOF
if "$PY" tools/axle_gen.py "$WORK/c2.json" --name jobs --out "$WORK" --check; then
  echo "FAIL: --check should detect drift"; exit 1
fi
"$PY" tools/axle_gen.py "$WORK/c2.json" --name jobs --out "$WORK" --emit-missing | grep -q "missing: ExtraProcessor"
echo "drift + emit-missing: OK"

echo "== input-validation rejections (must exit nonzero) =="
if "$PY" tools/axle_gen.py "$CONTRACT" --name "bad-name" --out "$WORK/bad" 2>/dev/null; then
  echo "FAIL: invalid --name accepted"; exit 1; fi
cat > "$WORK/badsse.json" <<'EOF'
{"openapi":"3.0.3","paths":{"/x":{"post":{"operationId":"x","x-axle-kind":"sse"}}}}
EOF
if "$PY" tools/axle_gen.py "$WORK/badsse.json" --name x --out "$WORK/bs" 2>/dev/null; then
  echo "FAIL: sse non-GET accepted"; exit 1; fi
echo "{ not json" > "$WORK/bad.json"
if "$PY" tools/axle_gen.py "$WORK/bad.json" --name m --out "$WORK/m" 2>/dev/null; then
  echo "FAIL: malformed contract accepted"; exit 1; fi
cat > "$WORK/dup.json" <<'EOF'
{"openapi":"3.0.3","paths":{"/jobs/{id}":{"get":{"operationId":"a"}},"/jobs/{name}":{"get":{"operationId":"b"}}}}
EOF
if "$PY" tools/axle_gen.py "$WORK/dup.json" --name dup --out "$WORK/do" --check 2>/dev/null; then
  echo "FAIL: duplicate path pattern accepted"; exit 1; fi
echo "validation rejections: OK"

echo "== kebab-case path sanitization =="
cat > "$WORK/kebab.json" <<'EOF'
{"openapi":"3.0.3","paths":{"/lamp-control":{"post":{"x-axle-kind":"sync"}},"/lamp-status":{"get":{"x-axle-kind":"sync"}}}}
EOF
"$PY" tools/axle_gen.py "$WORK/kebab.json" --name kc --out "$WORK/kc" --init >/dev/null
grep -q "class LampControlProcessor" "$WORK/kc/include/lamp_control_processor.h" || { echo "FAIL: kebab not sanitized"; exit 1; }
grep -q "class LampStatusProcessor" "$WORK/kc/include/lamp_status_processor.h" || { echo "FAIL: kebab lamp-status"; exit 1; }
echo "kebab sanitization: OK"

echo "== resource-name collision + undeclared x-axle-in rejected =="
cat > "$WORK/coll.json" <<'EOF'
{"openapi":"3.0.3","paths":{"/Jobs":{"get":{"x-axle-kind":"sync"}},"/jobs":{"post":{"x-axle-kind":"sync"}}}}
EOF
if "$PY" tools/axle_gen.py "$WORK/coll.json" --name c --out "$WORK/co" 2>/dev/null; then
  echo "FAIL: resource-name collision accepted"; exit 1; fi
cat > "$WORK/badin.json" <<'EOF'
{"openapi":"3.0.3","paths":{"/x":{"post":{"x-axle-kind":"sync","x-axle-in":"Nope"}}}}
EOF
if "$PY" tools/axle_gen.py "$WORK/badin.json" --name b --out "$WORK/bi" 2>/dev/null; then
  echo "FAIL: undeclared x-axle-in accepted"; exit 1; fi
echo "collision + x-axle-in validation: OK"

echo "== extend hook receives store =="
grep -q "jobs_extend(srv, store)" "$WORK/src/jobs_routes.gen.cpp" || { echo "FAIL: extend not passed store"; exit 1; }
echo "extend(srv, store): OK"

echo "== YAML contract (PyYAML) =="
if "$PY" -c "import yaml" 2>/dev/null; then
  "$PY" tools/axle_gen.py examples/lamps_service/lamps.openapi.yaml --name lamps --out "$WORK/yaml" --init >/dev/null
  grep -q "class LampsSelftestProcessor" "$WORK/yaml/include/lamps_selftest_processor.h" || { echo "FAIL: YAML async processor"; exit 1; }
  grep -q "SseStream" "$WORK/yaml/include/lamps_events_processor.h" || { echo "FAIL: YAML sse processor"; exit 1; }
  echo "YAML generation: OK"
else
  echo "YAML generation: SKIP (PyYAML not installed)"
fi

echo "codegen_check: PASS"
