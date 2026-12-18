# 1. Use system libcurl for the client; defer vendoring

- Status: accepted
- Date: 2026-12

## Context

Axle's outbound client (unary, streaming, resumable download, SSE) needs a
battle-tested HTTP/TLS transport. The server already vendors cpp-httplib, but
driving its client side ourselves would mean owning connection management, TLS,
redirects, Range/resume and the long tail of HTTP edge cases. libcurl is the
de-facto standard for exactly this, has a stable C ABI, and is packaged on every
distro we target. The open question is whether to vendor libcurl under
`third_party/` (as we do for cpp-httplib, nlohmann/json and fmt) or depend on it
externally.

## Decision

Depend on libcurl externally; do not vendor it.

- **Linux**: link the system package (`libcurl4-openssl-dev`). Floor is **7.68**,
  enforced by a CI job that builds and runs the full suite against it.
- **Windows / cross builds**: build a static libcurl with the same toolchain
  (`tools/build_curl_zig.sh`, Schannel; or a cross gcc) and point
  `CMAKE_PREFIX_PATH` at it. `find_package(CURL REQUIRED)` consumes either form.
- The client sticks to long-stable curl APIs. The one newer option in use
  (`CURLOPT_REDIR_PROTOCOLS_STR`, 7.85+) is version-guarded with a
  `CURLOPT_REDIR_PROTOCOLS` bitmask fallback, so the 7.68 floor holds.

## Consequences

- No vendored C build to maintain; distro security patches for libcurl are
  inherited automatically, and the repo stays small.
- libcurl becomes a build **and runtime** dependency: the target rootfs must ship
  it (see DEPLOYMENT). Client TLS rides on libcurl's own backend, independent of
  the server's `AXLE_WITH_TLS`/OpenSSL — both gates must be on for end-to-end TLS.
- Vendoring is **deferred, not rejected**: if a target needs a hermetic build or a
  pinned curl, vendor a static HTTP-only build then; the `find_package(CURL)`
  seam already accepts a prefix-built copy unchanged.
