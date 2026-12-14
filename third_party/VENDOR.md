# Vendored third-party components

## cpp-httplib

- **Version:** v0.70.0
- **Pinned commit:** `1f59c57662156cc07bd7638b68534d90b430dff1`
- **SHA256 (httplib.h):** `88f0d91a6fb01ed4e33ebebb8ccfbd64fb6bb10e305d77a737f20e31b0c53e29`
- **Provenance:** verified byte-identical to a fresh official clone of tag v0.70.0 (2026-12).
- **Source:** https://github.com/yhirose/cpp-httplib
- **License:** MIT (see `cpp-httplib/LICENSE`)
- **Usage:** HTTP/1.1 engine, single header `httplib.h`.
- **Modifications:** none to the header. TLS is disabled by **not** defining
  `CPPHTTPLIB_OPENSSL_SUPPORT` (Axle does not link OpenSSL in v1).
- **Phase 0 finding (2026-12-12):** the earlier design baseline v0.16.0
  (`8438df4a953da398fc794387618a3c9676b2ba7e`) **lacks Unix domain socket support**.
  UDS was added upstream after v0.16.0; v0.70.0 supports it via
  `Server::set_address_family(AF_UNIX)` + `bind_to_port(path, 0)`. Baseline bumped
  to v0.70.0 and the core concurrency spike re-validated on it (injection,
  keep-alive occupancy, bounded saturation latency at 4 and 32 workers — all PASS).

## nlohmann/json

- **Version:** v3.11.3
- **Pinned commit:** `9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03`
- **Source:** https://github.com/nlohmann/json
- **License:** MIT (see `nlohmann-json/LICENSE.MIT`)
- **Usage:** JSON codec + config parsing; single header `single_include/nlohmann/json.hpp`.
- **Modifications:** none; pruned to `single_include/` + LICENSE.MIT + README.md.

## fmt

- **Version:** 11.0.2
- **Pinned commit:** `0c9fce2ffefecfdce794e1859584e25877b7b592`
- **Source:** https://github.com/fmtlib/fmt
- **License:** MIT (see `fmt/LICENSE`)
- **Usage:** log formatting; header-only (`FMT_HEADER_ONLY`), `include/fmt/`.
- **Modifications:** none; pruned to `include/` + LICENSE.

## Reproducible build policy

- Default offline build uses this vendored snapshot (pinned commit above).
- FetchContent (optional, online) must use the exact same tag/commit.
- Other deps (GoogleTest v1.15.2) are added in later phases with their own pinned
  entries here.
