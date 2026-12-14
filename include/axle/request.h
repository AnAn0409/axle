// SPDX-License-Identifier: Apache-2.0
// Axle Request — transport-neutral request view. No httplib types.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>
#include "axle/ctx.h"

namespace axle {

class Request {
 public:
  std::string method;
  std::string path;        // service prefix already stripped by engine/router
  std::string raw_query;
  std::string content_type;
  std::string transport;   // "svc" / "local" / transport id
  std::string peer_addr;   // remote IP (for CIDR filter)
  std::string peer_cert_subject;  // client cert CN (mTLS; empty if no TLS/cert)
  std::string body;
  std::string last_event_id;
  std::multimap<std::string, std::string> headers;
  std::map<std::string, std::string> params;  // path params {name}
  Ctx ctx;

  std::string_view query(std::string_view key) const;
  std::string_view param(std::string_view name) const;
  std::string_view header(std::string_view key) const;  // case-insensitive

  // Typed JSON helpers (no codegen). Business structs use NLOHMANN_DEFINE_TYPE;
  // res.json(struct) already serializes via nlohmann. Body validated by codec guard.
  nlohmann::json json() const;                  // parse body (throws if invalid)
  template <class T> T json_as() const { return json().get<T>(); }

  // Disconnect detection (httplib is_connection_closed). Cooperative checkpoint
  // for sync handlers; the async wait polls it to cancel on client disconnect.
  std::function<bool()> connection_closed_fn;
  bool client_disconnected() const { return connection_closed_fn && connection_closed_fn(); }
};

}  // namespace axle
