# Changelog

## [Unreleased]

### Added
- Initial Axle framework: bounded-concurrency C++17 HTTP control-plane server (cpp-httplib engine)
  with a generator-first workflow — OpenAPI 3 interface definition → `axle-gen` route table + DTOs + 501 skeleton
  → fill method bodies → `.so` under the generic `axle_host`. JSON codec, bounded execution groups,
  async (deadline → 504), SSE progress, cancellation, CIDR / rate-limit filters, Prometheus metrics +
  structured access-log, six-step graceful drain, systemd notify/watchdog, optional TLS/mTLS
  (OpenSSL ≥3.0), outbound client + EventSource. Tests under ASan/UBSan/TSan; prebuilt SDK packaging.
