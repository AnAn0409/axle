// SPDX-License-Identifier: Apache-2.0
// Axle soak + fault-injection test.
// Short soak: N requests all succeed, server stable. Faults: body over limit -> 413,
// unregistered codec -> 415. (A full 24h soak runs separately on a target host.)
#include "axle/axle.h"
#include "httplib.h"
#include "test_port.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

int main() {
  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = test_port(0);
  cfg.transports[0].workers = 8;
  cfg.transports[0].max_body_bytes = 1024;  // small limit to exercise 413
  cfg.admin_enabled = false;
  axle::Server srv(cfg);
  std::atomic<long> handled{0};
  srv.get("/ping", [&](const axle::Request&, axle::Response& res) {
    handled.fetch_add(1);
    res.text("ok");
  });
  srv.post("/echo", [](const axle::Request& req, axle::Response& res) {
    res.json({{"n", req.body.size()}});
  });
  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (!srv.is_running()) { std::printf("soak: FAIL server not running\n"); return 1; }

  httplib::Client cli("127.0.0.1", test_port(0));
  cli.set_connection_timeout(2);
  cli.set_read_timeout(2);
  cli.set_keep_alive(true);

  const int N = 300;
  int ok = 0, fail = 0;
  for (int i = 0; i < N; ++i) {
    auto r = cli.Get("/ping");
    if (r && r->status == 200) ++ok; else ++fail;
  }

  // Fault injection
  std::string big(2000, 'x');  // > 1024 limit
  auto r413 = cli.Post("/echo", big, "application/octet-stream");
  bool got413 = r413 && r413->status == 413;
  auto r415 = cli.Post("/echo", "hi", "text/plain");  // unregistered codec
  bool got415 = r415 && r415->status == 415;
  auto r200 = cli.Post("/echo", "{\"a\":1}", "application/json");
  bool got200 = r200 && r200->status == 200;

  srv.stop();
  t.join();

  std::printf("soak: %d/%d ok fail=%d handled=%ld | 413=%d 415=%d 200=%d\n",
              ok, N, fail, handled.load(), got413, got415, got200);
  bool pass = (ok == N) && (fail == 0) && got413 && got415 && got200;
  std::printf("soak: %s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
