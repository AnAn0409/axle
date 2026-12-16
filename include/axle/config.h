// SPDX-License-Identifier: Apache-2.0
// Axle Config — JSON, fail-fast, no hot reload. cgroup lives in the
// supervisor (systemd unit), NOT here.
#pragma once
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace axle {

struct TransportConfig {
  std::string id = "svc";
  std::string type = "http1";  // "http1" (TCP) | "unix" (UDS)
  std::string bind = "127.0.0.1";
  std::string path;            // UDS socket path (type=="unix")
  int port = 18080;
  int workers = 32;
  int backlog = 64;
  int keep_alive_timeout_s = 5;
  int read_timeout_ms = 15000;
  int write_timeout_ms = 10000;
  std::size_t max_body_bytes = 8388608;
};

struct RouteOverride {
  std::string match;     // "METHOD /pattern", e.g. "POST /jobs"
  int timeout_ms = 0;    // tighten async deadline (0 = no override); widening rejected
  int queue_limit = 0;   // reserved: execution-group queue cap
};

struct TlsConfig {
  std::string cert;        // server cert PEM path (enables TLS when set + AXLE_WITH_TLS build)
  std::string key;         // server private key path
  std::string client_ca;   // client CA path for mTLS (empty = no client-cert verify)
};

// One plugin entry. `config` is opaque business config the host passes verbatim
// to the plugin's axle_register; the framework never interprets it. In axle.json
// a plugin may be a bare path string (config defaults to {}) or {path, config}.
struct PluginSpec {
  std::string path;                                  // plugin .so/.dll path
  nlohmann::json config = nlohmann::json::object();  // passed to the plugin as-is
};

struct Config {
  int schema_version = 1;
  std::vector<TransportConfig> transports;
  std::string log_level = "info";
  bool access_log = true;
  int slow_request_ms = 3000;
  int drain_timeout_ms = 8000;    // bounded drain budget
  int stall_threshold_ms = 5000;  // watchdog stall threshold
  bool admin_enabled = true;      // separate admin transport
  std::string admin_bind = "127.0.0.1";
  int admin_port = 18081;
  int admin_workers = 4;
  std::vector<std::string> allow_cidr;  // empty = allow all (network filter, not auth)
  int rate_limit_per_sec = 0;           // 0 = disabled
  std::string auth_hook;                // reserved; business auth via use()
  std::vector<PluginSpec> plugins;      // plugin .so paths + per-plugin business config
  bool strict_plugins = true;           // host: any plugin load failure -> exit nonzero
                                        // (fail-fast under supervisor); false = lenient skip
  std::string log_sink = "stdout";      // stdout | file | null
  std::string log_path;                 // file sink path
  int log_rotate_mb = 16;
  int log_keep = 4;
  std::vector<RouteOverride> route_overrides;  // tighten-only per-route
  TlsConfig tls;                               // TLS/mTLS (requires AXLE_WITH_TLS build)

  static Config defaults();
  // Fail-fast: invalid schema/value -> throws std::runtime_error with precise cause.
  // Comments allowed (nlohmann allow_comments=true).
  static Config load(const std::string& path);
};

}  // namespace axle
