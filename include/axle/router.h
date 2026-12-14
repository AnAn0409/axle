// SPDX-License-Identifier: Apache-2.0
// Axle Router — multi-param paths + optional prefix; 405+Allow.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "axle/completion.h"
#include "axle/sse_stream.h"

namespace axle {

class Request;
class Response;

// Public simple handler signature. Execution modes are internal policy.
using Handler = std::function<void(const Request&, Response&)>;
using StreamHandler = std::function<void(const Request&, SseStream)>;
// Async: handler may post work and return kOk (pending); first Completion::Finish
// wins; engine waits up to deadline_ms then 504. The task MUST write Response BEFORE
// calling Finish (the engine reads it only after Finish, via Completion's happens-before).
// On timeout/disconnect the engine finalizes from a separate Response and never reads the
// task's, so a late write is race-free; shared_ptr ownership keeps it alive (no UAF).
using AsyncHandler =
    std::function<Status(const Request&, std::shared_ptr<Response>, Completion&)>;

enum class Mode { kSync, kGroup, kAsync, kStream };

struct Route {
  std::string method;
  std::string pattern;  // "/ops/{id}", "/entities/{e}/areas/{a}"
  Handler handler;
  StreamHandler stream_handler;  // for kStream
  AsyncHandler async_handler;    // for kAsync
  int deadline_ms = 0;
  Mode mode = Mode::kSync;
};

struct MatchResult {
  const Route* route = nullptr;                 // nullptr + path_hit => 405
  std::map<std::string, std::string> params;
  bool path_hit = false;
  std::string allow;                            // Allow header value for 405
};

class Router {
 public:
  void add(std::string_view method, std::string_view pattern, Handler h,
           Mode m = Mode::kSync);
  void add_stream(std::string_view pattern, StreamHandler h);  // GET, kStream
  void add_async(std::string_view method, std::string_view pattern, AsyncHandler h,
                 int deadline_ms);
  // Tighten an async route's deadline. Returns 0 ok, 1 widening (reject), -1 not found.
  int override_timeout(std::string_view method, std::string_view pattern, int timeout_ms);
  MatchResult match(std::string_view method, std::string_view path) const;
  const std::vector<Route>& routes() const { return routes_; }

 private:
  std::vector<Route> routes_;
};

}  // namespace axle
