// SPDX-License-Identifier: Apache-2.0
// USER-OWNED extend hook for lamps. The generated entry calls lamps_extend(srv, store) after
// registering the contract routes. This is the only hand-written registration point: add
// middleware (filters) and special endpoints not in the contract. store holds the shared business state.
#include "axle/axle.h"
#include "lamps_store.h"
#include <cctype>

void lamps_extend(axle::Server& srv, std::shared_ptr<LampsStore> store) {
  // Middleware (filter): token auth on EVERY route except /health and the SSE stream
  // (/lamps/events) — reads and the /logs download are protected too. The EventSource client
  // cannot send custom headers, hence the SSE exemption.
  srv.use([](const axle::Request& req, axle::Response&) -> axle::Status {
    if (req.path == "/health" || req.path == "/lamps/events") return axle::Status();
    if (req.header("Authorization") != "Bearer lamp-secret")
      return axle::Status(axle::Code::kUnauthenticated);        // 401 short-circuit
    return axle::Status();                                       // pass
  });

  // Special endpoint (not in the contract): /health reads shared state from store.
  srv.get("/health", [store](const axle::Request&, axle::Response& res) {
    std::lock_guard<std::mutex> lk(store->mu);
    int on = 0;
    for (const auto& [id, lamp] : store->lamps)
      if (lamp.on) on++;
    res.json({{"ok", true}, {"lamps_on", on}});
  });

  // Data-plane download (not in the contract): stream a log artifact for
  // resumable download. Response::file() hands the path to the engine, which
  // mmap's + chunks it; Range/206, 404 (missing) and 416 (bad range) are the
  // engine's job. The name is restricted to a safe token so a request cannot
  // escape log_dir via traversal ("..", "/", "\", ":"). Auth applies (not exempt).
  srv.get("/logs/{name}/content", [store](const axle::Request& req, axle::Response& res) {
    auto name = req.param("name");
    bool safe = !name.empty() && name.find("..") == std::string_view::npos;
    for (char c : name)
      if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-'))
        safe = false;
    if (!safe) { res.error(axle::Status(axle::Code::kInvalidArgument)); return; }
    res.file((store->log_dir / std::string(name)).string(),
             "text/plain; charset=" + store->cfg.charset);
  });
}
