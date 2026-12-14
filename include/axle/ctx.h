// SPDX-License-Identifier: Apache-2.0
// Axle Ctx — request context with cooperative cancellation chain.
// shared_ptr-resident state (no dangling); generation-checked handle: after end()
// (response sent) every operation reports cancelled. Parent cancel cascades to
// children; child cancel does NOT affect parent. Background jobs use a service
// JobCtx, never the request Ctx.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace axle {

class Ctx {
 public:
  Ctx();
  explicit Ctx(std::string rid);

  const std::string& rid() const;
  bool cancelled() const;
  void cancel();

  bool has_deadline() const;
  std::chrono::steady_clock::time_point deadline() const;
  std::int64_t remaining_ms() const;  // INT64_MAX if no deadline

  // Outbound child: deadline = min(parent, now+ms); inherits parent cancel.
  Ctx child_with_timeout(std::int64_t ms) const;

  // Engine: terminate generation after the response is sent.
  void end();

  struct State;

 private:
  explicit Ctx(std::shared_ptr<State> s);
  std::shared_ptr<State> state_;
};

}  // namespace axle
