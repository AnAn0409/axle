// SPDX-License-Identifier: Apache-2.0
// Axle Server — library-mode facade. User writes main(), links
// libaxle, registers routes in code. pimpl hides httplib (no leak in public header).
#pragma once
#include <memory>
#include <string_view>
#include "axle/config.h"
#include "axle/executor.h"
#include "axle/filter.h"
#include "axle/platform.h"
#include "axle/router.h"

namespace axle {

class Server {
 public:
  explicit Server(Config cfg);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  Server& get(std::string_view path, Handler h);
  Server& post(std::string_view path, Handler h);
  Server& put(std::string_view path, Handler h);
  Server& del(std::string_view path, Handler h);
  Server& patch(std::string_view path, Handler h);
  Server& route(std::string_view method, std::string_view path, Handler h);
  Server& use(Middleware mw);  // pre-handler middleware (auth / custom gates)

  Executor executor(std::string_view name);  // named bounded background group
  Server& sse(std::string_view path, StreamHandler h);  // SSE stream route (GET)
  Server& async_route(std::string_view method, std::string_view path, AsyncHandler h,
                      int deadline_ms);  // async: pending + Completion + deadline
  Server& platform(IPlatformAgent* agent);  // optional supervisor agent (watchdog/notify)
  Server& on_start(std::function<void()> fn);   // service startup hook
  Server& on_drain(std::function<void()> fn);   // drain begin: SSE still legal, push final events
  Server& on_unload(std::function<void()> fn);  // after streams closed: cleanup

  void run();   // blocks; SIGTERM -> bounded drain
  void stop();
  bool is_running() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace axle
