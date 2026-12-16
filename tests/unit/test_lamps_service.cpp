// SPDX-License-Identifier: Apache-2.0
// lamps_service interface-definition demo tests: sync query/open/brightness, async selfTest (deadline),
// SSE events. One processor per command, shared LampsStore. Routes from the gen table.
#include "axle/axle.h"
#include "httplib.h"
#include "lamps_routes.gen.h"
#include "test_port.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

static void wait_up(axle::Server& s) {
  for (int i = 0; i < 300 && !s.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };
  const int PORT = test_port(0);

  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = PORT; cfg.admin_enabled = false;
  axle::Server srv(cfg);
  // Business config flows in through the plugin entry; pass it directly here.
  // A non-default charset proves it reaches the store and the download handler.
  nlohmann::json config = {{"charset", "ascii"}};
  register_lamps_routes_gen(srv, config);

  std::thread t([&] { srv.run(); });
  wait_up(srv);
  httplib::Client cli("127.0.0.1", PORT);
  cli.set_connection_timeout(2, 0);
  cli.set_read_timeout(5, 0);
  cli.set_default_headers({{"Authorization", "Bearer lamp-secret"}});  // extend-hook auth

  auto q = cli.Get("/lamps/1");
  ck(q && q->status == 200 && q->body.find("50") != std::string::npos, "GET /lamps/1 -> brightness 50");
  auto open = cli.Post("/lamps/open", "{\"ids\":[1,2]}", "application/json");
  ck(open && open->status == 200 && open->body.find("\"on\":true") != std::string::npos,
     "POST /lamps/open -> on:true");
  auto br = cli.Post("/lamps/brightness", "{\"ids\":[1],\"delta\":20}", "application/json");
  ck(br && br->status == 200 && br->body.find("70") != std::string::npos,
     "POST /lamps/brightness delta 20 -> lum 70");
  auto st = cli.Post("/lamps/selfTest", "{\"ids\":[1,2]}", "application/json");
  ck(st && st->status == 200 && st->body.find("passed") != std::string::npos,
     "POST /lamps/selfTest (async) -> passed/failed");

  std::atomic<int> events{0};
  {
    axle::EventSource es("127.0.0.1", PORT, "/lamps/events");
    es.on_event([&](const std::string&, const std::string&, const std::string&) {
      events.fetch_add(1);
    });
    es.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    es.stop();
  }
  ck(events.load() >= 1, "SSE /lamps/events received events");

  // extend hook: /health special endpoint (exempt from auth, reads store).
  auto health = cli.Get("/health");
  ck(health && health->status == 200 && health->body.find("lamps_on") != std::string::npos,
     "GET /health (extend hook) -> lamps_on");
  // extend hook: auth middleware rejects a token-less write command with 401.
  httplib::Client noauth("127.0.0.1", PORT);
  noauth.set_connection_timeout(2, 0);
  auto denied = noauth.Post("/lamps/open", "{\"ids\":[1]}", "application/json");
  ck(denied && denied->status == 401, "write command without token -> 401");

  // extend hook: data-plane download (Response::file -> Range/206 resumable).
  auto dl = cli.Get("/logs/lamp-1.log/content");
  ck(dl && dl->status == 200 && dl->body.find("self-test") != std::string::npos,
     "GET /logs/lamp-1.log/content -> 200 download");
  ck(dl && dl->get_header_value("Content-Type").find("charset=ascii") != std::string::npos,
     "download Content-Type reflects the configured charset");
  auto part = cli.Get("/logs/lamp-1.log/content", httplib::Headers{{"Range", "bytes=0-5"}});
  ck(part && part->status == 206, "download Range bytes=0-5 -> 206 (resumable)");
  auto bad = cli.Get("/logs/a..b/content");
  ck(bad && bad->status == 400, "unsafe log name (..) -> 400 (traversal guard)");

  srv.stop();
  t.join();
  std::printf("test_lamps_service: %s (sse_events=%d)\n", fail ? "FAIL" : "OK", events.load());
  return fail ? 1 : 0;
}
