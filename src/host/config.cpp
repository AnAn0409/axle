// SPDX-License-Identifier: Apache-2.0
#include "axle/config.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace axle {

Config Config::defaults() {
  Config c;
  c.transports.push_back(TransportConfig{});
  return c;
}

Config Config::load(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("config: cannot open " + path);
  std::stringstream ss;
  ss << f.rdbuf();
  nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, /*allow_exceptions=*/true,
                                           /*ignore_comments=*/true);
  Config c;
  if (j.contains("schema_version")) {
    c.schema_version = j["schema_version"].get<int>();
    if (c.schema_version != 1)
      throw std::runtime_error("config: unsupported schema_version " + std::to_string(c.schema_version));
  }
  if (j.contains("transports")) {
    c.transports.clear();
    for (const auto& t : j["transports"]) {
      TransportConfig tc;
      tc.id = t.value("id", tc.id);
      tc.type = t.value("type", tc.type);
      tc.bind = t.value("bind", tc.bind);
      tc.path = t.value("path", tc.path);
      tc.port = t.value("port", tc.port);
      tc.workers = t.value("workers", tc.workers);
      tc.backlog = t.value("backlog", tc.backlog);
      tc.keep_alive_timeout_s = t.value("keep_alive_timeout_s", tc.keep_alive_timeout_s);
      tc.read_timeout_ms = t.value("read_timeout_ms", tc.read_timeout_ms);
      tc.write_timeout_ms = t.value("write_timeout_ms", tc.write_timeout_ms);
      tc.max_body_bytes = t.value("max_body_bytes", tc.max_body_bytes);
      if (tc.workers <= 0) throw std::runtime_error("config: transport workers must be > 0");
      if (tc.type != "http1" && tc.type != "unix")
        throw std::runtime_error("config: unknown transport type " + tc.type);
      c.transports.push_back(tc);
    }
  }
  if (c.transports.empty()) c.transports.push_back(TransportConfig{});
  c.log_level = j.value("log_level", c.log_level);
  if (j.contains("logging")) c.log_level = j["logging"].value("level", c.log_level);
  c.access_log = j.value("access_log", c.access_log);
  c.slow_request_ms = j.value("slow_request_ms", c.slow_request_ms);
  if (j.contains("lifecycle")) {
    const auto& lc = j["lifecycle"];
    if (lc.contains("shutdown"))
      c.drain_timeout_ms = lc["shutdown"].value("drain_timeout_ms", c.drain_timeout_ms);
    c.stall_threshold_ms = lc.value("stall_threshold_ms", c.stall_threshold_ms);
  }
  if (j.contains("admin")) {
    const auto& a = j["admin"];
    c.admin_enabled = a.value("enabled", c.admin_enabled);
    c.admin_bind = a.value("bind", c.admin_bind);
    c.admin_port = a.value("port", c.admin_port);
    c.admin_workers = a.value("workers", c.admin_workers);
  }
  if (j.contains("security")) {
    const auto& sec = j["security"];
    if (sec.contains("allow_cidr"))
      for (const auto& cidr : sec["allow_cidr"]) c.allow_cidr.push_back(cidr.get<std::string>());
    c.auth_hook = sec.value("auth_hook", c.auth_hook);
  }
  c.rate_limit_per_sec = j.value("rate_limit_per_sec", c.rate_limit_per_sec);
  if (j.contains("tls")) {
    c.tls.cert = j["tls"].value("cert", "");
    c.tls.key = j["tls"].value("key", "");
    c.tls.client_ca = j["tls"].value("client_ca", "");
  }
  if (j.contains("plugins"))
    for (const auto& p : j["plugins"]) {
      if (p.is_string()) {
        c.plugins.push_back(PluginSpec{p.get<std::string>(), nlohmann::json::object()});
      } else if (p.is_object() && p.contains("path") && p["path"].is_string()) {
        PluginSpec ps;
        ps.path = p["path"].get<std::string>();
        if (p.contains("config_file") && p["config_file"].is_string()) {
          // Business config in its own file (separate ownership from the framework
          // config), resolved relative to this axle.json's directory.
          auto cf = std::filesystem::path(path).parent_path() / p["config_file"].get<std::string>();
          std::ifstream in(cf);
          if (!in) throw std::runtime_error("config: cannot open plugin config_file " + cf.string());
          std::stringstream ss2;
          ss2 << in.rdbuf();
          ps.config = nlohmann::json::parse(ss2.str(), nullptr, /*allow_exceptions=*/true,
                                            /*ignore_comments=*/true);
        } else if (p.contains("config")) {
          ps.config = p["config"];
        }
        c.plugins.push_back(std::move(ps));
      } else {
        throw std::runtime_error(
            R"(plugins[] entry must be a path string or {"path":..., "config"|"config_file":...})");
      }
    }
  c.strict_plugins = j.value("strict_plugins", c.strict_plugins);
  if (j.contains("route_overrides"))
    for (const auto& o : j["route_overrides"]) {
      RouteOverride ro;
      ro.match = o.value("match", "");
      ro.timeout_ms = o.value("timeout_ms", 0);
      ro.queue_limit = o.value("queue_limit", 0);
      c.route_overrides.push_back(ro);
    }
  if (j.contains("logging")) c.log_level = j["logging"].value("level", c.log_level);
  if (j.contains("logging") && j["logging"].contains("sink")) {
    const auto& sk = j["logging"]["sink"];
    c.log_sink = sk.value("type", c.log_sink);
    c.log_path = sk.value("path", c.log_path);
    c.log_rotate_mb = sk.value("rotate_mb", c.log_rotate_mb);
    c.log_keep = sk.value("keep", c.log_keep);
  }
  return c;
}

}  // namespace axle
