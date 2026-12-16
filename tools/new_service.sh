#!/usr/bin/env bash
# Scaffold a new service the generator-first way (host mode): starter interface definition -> axle-gen
# (one processor per command, headers in include/, sources in src/) -> zero-maintenance CMake
# + axle.json + systemd unit + test stub. You edit the interface definition, regenerate, fill handler bodies.
#
#   tools/new_service.sh <name> [port] [dest_dir]
#
# Requires python3 (axle-gen). Build against the SDK or the axle tree, run under the fixed host:
#   cd <dest>/<name>
#   cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle
#   cmake --build build
#   ../path/to/axle_host --config axle.json
set -euo pipefail

NAME="${1:?usage: new_service.sh <name> [port] [dest_dir]}"
PORT="${2:-18080}"
DEST="${3:-.}"
HERE="$(cd "$(dirname "$0")" && pwd)"
PY="${PYTHON:-python3}"
command -v "$PY" >/dev/null || { echo "error: python3 required (axle-gen)"; exit 1; }

OUT="$DEST/$NAME"
[ -e "$OUT" ] && { echo "error: $OUT already exists"; exit 1; }
mkdir -p "$OUT/tests" "$OUT/deploy"
CAP="$(printf '%s' "${NAME:0:1}" | tr '[:lower:]' '[:upper:]')${NAME:1}"

# Starter interface definition (YAML): one command (GET + POST). Add a command = add a path;
# then regenerate. YAML is dev-time only (needs PyYAML); the deployed artifact is the .so.
cat > "$OUT/$NAME.openapi.yaml" <<EOF
openapi: 3.0.3
x-axle-executor: $NAME
paths:
  /$NAME:
    get:  { x-axle-kind: sync }
    post: { x-axle-kind: sync }
components:
  schemas:
    $CAP:
      type: object
      properties:
        name: { type: string }
EOF

# Generate: include/ (context + processor headers + gen routes/DTO) + src/ (processor stubs +
# gen routes + extend hook). User-owned files never overwritten.
"$PY" "$HERE/axle_gen.py" "$OUT/$NAME.openapi.yaml" --name "$NAME" --out "$OUT" --init

# Plugin entry: the gen table wires one processor per command and calls your extend hook.
cat > "$OUT/plugin_entry.cpp" <<EOF
// SPDX-License-Identifier: Apache-2.0
#include <axle/plugin.h>
#include "${NAME}_routes.gen.h"
AXLE_PLUGIN {
  register_${NAME}_routes_gen(srv, config);
}
EOF

# Zero-maintenance host-mode CMake: GLOB src/*.cpp; headers in include/.
cat > "$OUT/CMakeLists.txt" <<EOF
cmake_minimum_required(VERSION 3.16)
project($NAME CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT TARGET axle)
  find_package(axle REQUIRED)   # -Daxle_DIR=<sdk>/lib/cmake/axle or CMAKE_PREFIX_PATH
  set(AXLE_LIB axle::axle)
  set(AXLE_SHARED axle::axle_shared)
else()
  set(AXLE_LIB axle)
  set(AXLE_SHARED axle_shared)
endif()
file(GLOB SOURCES CONFIGURE_DEPENDS "\${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
add_library(${NAME}_plugin MODULE plugin_entry.cpp \${SOURCES})
target_include_directories(${NAME}_plugin PRIVATE "\${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(${NAME}_plugin PRIVATE \${AXLE_SHARED})
set_target_properties(${NAME}_plugin PROPERTIES PREFIX "" WINDOWS_EXPORT_ALL_SYMBOLS ON)
enable_testing()
add_executable(test_$NAME tests/test_$NAME.cpp \${SOURCES})
target_include_directories(test_$NAME PRIVATE "\${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(test_$NAME PRIVATE \${AXLE_LIB})
add_test(NAME $NAME COMMAND test_$NAME)
EOF

cat > "$OUT/axle.json" <<EOF
{ "transports": [ { "bind": "127.0.0.1", "port": $PORT } ],
  "admin": { "enabled": false },
  "plugins": [ { "path": "./build/${NAME}_plugin.so", "config_file": "${NAME}.config.json" } ] }
EOF

# Business config (separate from the framework config above): the host passes it
# verbatim to axle_register(srv, config); the store constructor parses it.
cat > "$OUT/${NAME}.config.json" <<EOF
{
  // ${NAME} business config — edit freely. Passed verbatim to the plugin's
  // axle_register(srv, config); parse it in the store ctor (config.get<MyCfg>()).
}
EOF

cat > "$OUT/deploy/$NAME.service" <<EOF
[Unit]
Description=$NAME (Axle control-plane + data-plane service)
After=network-online.target
Wants=network-online.target

[Service]
Type=notify
ExecStart=/opt/$NAME/bin/axle_host --config /etc/$NAME/axle.json
WatchdogSec=10
TimeoutStopSec=12
Restart=on-failure
RestartSec=5
CPUQuota=100%
MemoryMax=64M
NoNewPrivileges=true
ProtectSystem=full

[Install]
WantedBy=multi-user.target
EOF

# Test stub: a fresh skeleton serves 501 (stub) — proves gen routes + build work.
cat > "$OUT/tests/test_$NAME.cpp" <<EOF
#include "axle/axle.h"
#include "${NAME}_routes.gen.h"
#include <chrono>
#include <cstdio>
#include <thread>
int main() {
  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = $PORT; cfg.admin_enabled = false;
  axle::Server srv(cfg);
  register_${NAME}_routes_gen(srv, nlohmann::json::object());
  std::thread t([&]{ srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  axle::Client cli("127.0.0.1", $PORT);
  auto r = cli.get("/$NAME");
  srv.stop(); t.join();
  std::printf("test_$NAME: %s (status=%d)\\n", (r.status == 501) ? "OK" : "FAIL", r.status);
  return r.status == 501 ? 0 : 1;
}
EOF

cat > "$OUT/README.md" <<EOF
# $NAME

Generator-first service (host mode). One processor per command; headers in \`include/\`,
sources in \`src/\`. Edit the interface definition, regenerate, fill handler bodies:

\`\`\`sh
python3 <axle>/tools/axle_gen.py $NAME.openapi.yaml --name $NAME --out . --init
# fill src/*_processor.cpp bodies + include/${NAME}_store.h state (thread-safe)
cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle && cmake --build build
../axle_host --config axle.json
\`\`\`

Auth / special endpoints go in \`src/${NAME}_extend.cpp\` (the extend hook). Concurrency
contract: see the Axle User Guide "Writing a business service".
EOF

echo "created $OUT (service $NAME, port $PORT)"
echo "next: edit $OUT/$NAME.openapi.yaml, regenerate, fill src/*_processor.cpp, build"
