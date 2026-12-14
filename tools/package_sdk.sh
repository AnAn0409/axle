#!/usr/bin/env bash
# Build a prebuilt Axle SDK tarball: headers (axle + vendored deps) + libs + host bin
# + cmake package config + plugin template + docs. Users consume it without building
# the framework. Run on the target platform (Linux for the linux SDK).
#   tools/package_sdk.sh [version] [platform]
set -euo pipefail
cd "$(dirname "$0")/.."

VER="${1:-0.1.0}"
PLATFORM="${2:-linux-x86_64}"
ROOT="axle-sdk-${VER}-${PLATFORM}"
PREFIX="$(pwd)/${ROOT}"

echo "== extend + build (Release) =="
cmake -S . -B build-sdk -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="${PREFIX}"
cmake --build build-sdk
cmake --install build-sdk

echo "== assemble contract demo + docs + generator =="
mkdir -p "${ROOT}/template" "${ROOT}/docs" "${ROOT}/tools"
# ship the lamps_service interface definition demo (definition + gen + filled skeleton + extend hook).
cp -r examples/lamps_service "${ROOT}/template/lamps_service"
rm -rf "${ROOT}/template/lamps_service/build"
cp tools/new_service.sh "${ROOT}/tools/new_service.sh"
# interface-definition code generator (the product entry; JSON zero-dep, YAML needs PyYAML).
mkdir -p "${ROOT}/cmake"
cp tools/axle_gen.py "${ROOT}/tools/axle_gen.py"
cp cmake/axle_gen.cmake "${ROOT}/cmake/axle_gen.cmake"
cp docs/USER_GUIDE.md docs/DEPLOYMENT.md "${ROOT}/docs/"
cp README.md LICENSE NOTICE THIRD_PARTY_NOTICES.md "${ROOT}/"

cat > "${ROOT}/USING_SDK.md" <<'EOF'
# Using the Axle SDK (prebuilt)

You do NOT need to build the framework. Layout:
  include/        axle headers + vendored deps (httplib, nlohmann/json, fmt)
                  + systemd/systemd_agent.h (platform adapter)
  lib/            libaxle.a (static), libaxle_shared.so (plugin mode),
                  libaxle_adapters.a (systemd adapter, library mode)
  bin/axle_host   generic plugin host (auto systemd notify/watchdog)
  lib/cmake/axle/ find_package(axle) config
  template/       lamps_service/ (complete interface definition demo: definition + gen + skeleton + hook)
  tools/          new_service.sh (scaffold) + axle_gen.py (interface-definition code generator)
  cmake/          axle_gen.cmake (axle_generate() build wrapper)
  docs/           user guide / deployment

## Scaffold a new service (the product entry)
  bash tools/new_service.sh mysvc 18080 .
  cd mysvc
  # edit mysvc.openapi.yaml (paths, x-axle-kind, schemas), then generate:
  python3 ../tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
  # fill src/*_processor.cpp bodies + include/mysvc_context.h state (thread-safe)
  cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle
  cmake --build build
  ../bin/axle_host --config axle.json   # host mode: fixed host loads mysvc_plugin.so

## Interface definition demo
  cd template/lamps_service   # complete interface definition -> generate -> fill -> .so example

## Library mode (your own main, for embedding / custom lifecycle)
  find_package(axle REQUIRED PATHS <sdk>/lib/cmake/axle NO_DEFAULT_PATH)
  target_link_libraries(your_app PRIVATE axle::axle)

## Interface definition codegen (axle-gen)
  # OpenAPI 3 interface definition -> one processor per command (include/ headers + src/ sources)
  # + shared Context + DTOs + 501 skeleton.
  python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
  # fill src/*_processor.cpp bodies + include/mysvc_context.h state; gen files regenerate.
  python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --check        # CI gate
  python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --emit-missing
  # CMake: include(<sdk>/cmake/axle_gen.cmake); axle_generate(TARGET app CONTRACT ... OUT ... NAME mysvc)
  # JSON interface definitions need no deps; YAML needs PyYAML (pip install pyyaml).

## systemd supervision
  Plugin mode: axle_host auto-wires systemd notify/watchdog when NOTIFY_SOCKET is
  set (Type=notify + WatchdogSec units work with no extra code). Just point the
  unit's ExecStart at axle_host --config /etc/myapp/axle.json.
  Library mode: link the adapter and wire it yourself:
    target_link_libraries(your_app PRIVATE axle::axle axle::axle_adapters)
    #include "systemd/systemd_agent.h"
    axle::SystemdAgent agent; srv.platform(&agent);  // agent must outlive srv.run()

Note: the SDK is platform-specific (this tarball: linux-x86_64). Plugins must be
built with a compatible toolchain/ABI against this SDK's shared lib.
EOF

echo "== tar =="
tar czf "${ROOT}.tar.gz" "${ROOT}"
echo "built ${ROOT}.tar.gz"
