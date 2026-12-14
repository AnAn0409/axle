#!/usr/bin/env bash
# Build a static, Schannel-backed libcurl using the project's own zig toolchain.
#
# Why build it instead of grabbing a prebuilt package:
#   - same compiler as axle (zig cc)  -> zero ABI / header-path conflicts
#   - static (libcurl.a)              -> no DLL search-path hell at runtime
#   - Schannel (Windows native TLS)   -> no OpenSSL dependency to ship
#   - HTTP-only, every optional dep off -> minimal, reproducible
#
# Output: third_party/curl-prefix/{include,lib,lib/cmake/CURL}
# Then configure axle with:  -DCMAKE_PREFIX_PATH=<repo>/third_party/curl-prefix
#
# Linux/CI does NOT use this script: apt install libcurl4-openssl-dev is enough.
set -euo pipefail

CURL_VERSION="${CURL_VERSION:-8.24.0}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/.curlbuild"
PREFIX="$ROOT/third_party/curl-prefix"

# zig-cc.bat must be handed to CMake as a Windows-style path (D:/...), not /d/...
# CMake cannot derive ar/ranlib from a .bat compiler wrapper, so pass them too
# (else the static-lib link fails with CMAKE_AR-NOTFOUND).
ZIG_CC="$(cygpath -m "$ROOT/cmake/zig-cc.bat" 2>/dev/null || echo "$ROOT/cmake/zig-cc.bat")"
ZIG_AR="$(cygpath -m "$ROOT/cmake/zig-ar.bat" 2>/dev/null || echo "$ROOT/cmake/zig-ar.bat")"
ZIG_RANLIB="$(cygpath -m "$ROOT/cmake/zig-ranlib.bat" 2>/dev/null || echo "$ROOT/cmake/zig-ranlib.bat")"

mkdir -p "$WORK"
cd "$WORK"

if [ ! -d "curl-$CURL_VERSION" ]; then
  if [ ! -s "curl-$CURL_VERSION.tar.gz" ]; then
    echo ">> downloading curl $CURL_VERSION from curl.se (resumable) ..."
    curl -fL --retry 8 --retry-delay 3 -C - -o "curl-$CURL_VERSION.tar.gz" \
      "https://curl.se/download/curl-$CURL_VERSION.tar.gz"
  fi
  echo ">> verifying + extracting ..."
  gzip -t "curl-$CURL_VERSION.tar.gz"
  tar xzf "curl-$CURL_VERSION.tar.gz"
fi

echo ">> configuring (static, Schannel, HTTP-only, no external deps) ..."
# --fresh: CMake caches the derived archiver in CMakeFiles/<ver>/CMakeCCompiler.cmake
# and a plain reconfigure will NOT regenerate it, so a stale CMAKE_AR-NOTFOUND stays
# baked into the static-lib link rule. --fresh forces clean compiler re-detection.
cmake --fresh -G Ninja -S "$WORK/curl-$CURL_VERSION" -B "$WORK/build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER="$ZIG_CC" \
  -DCMAKE_AR="$ZIG_AR" \
  -DCMAKE_RANLIB="$ZIG_RANLIB" \
  -DCMAKE_C_COMPILER_AR="$ZIG_AR" \
  -DCMAKE_C_COMPILER_RANLIB="$ZIG_RANLIB" \
  -DCMAKE_INSTALL_PREFIX="$(cygpath -m "$PREFIX" 2>/dev/null || echo "$PREFIX")" \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_CURL_EXE=OFF -DBUILD_EXAMPLES=OFF \
  -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF \
  -DCURL_ENABLE_SSL=ON -DCURL_USE_SCHANNEL=ON -DCURL_USE_OPENSSL=OFF \
  -DHTTP_ONLY=ON \
  -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF \
  -DUSE_LIBIDN2=OFF -DCURL_USE_LIBPSL=OFF \
  -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF \
  -DUSE_NGHTTP2=OFF -DUSE_NGTCP2=OFF -DUSE_QUICHE=OFF -DUSE_MSH3=OFF \
  -DCURL_DISABLE_WEBSOCKETS=ON

echo ">> building ..."
cmake --build "$WORK/build"

echo ">> installing to $PREFIX ..."
cmake --install "$WORK/build"

echo ">> done."
echo "   Now configure axle with:"
echo "     cmake -S . -B build-zig -G Ninja \\"
echo "       -DCMAKE_CXX_COMPILER=$ROOT/cmake/zig-cxx.bat \\"
echo "       -DCMAKE_PREFIX_PATH=$(cygpath -m "$PREFIX" 2>/dev/null || echo "$PREFIX")"
