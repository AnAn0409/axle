// SPDX-License-Identifier: Apache-2.0
// HTTP-level fault injection. Codec/body faults and
// rate-limit are isolated on separate servers (rate-limit runs before codec guard,
// so a tight rate would mask 415/400). CIDR 403 is covered by unit test_filter.
#include "axle/axle.h"
#include "test_port.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

static void echo_route(axle::Server& srv) {
  srv.post("/echo", [](const axle::Request& req, axle::Response& res) {
    res.json({{"n", req.body.size()}});
  });
}

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };
  auto wait_up = [](axle::Server& s) {
    for (int i = 0; i < 300 && !s.is_running(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  };

  // Server A: body limit + codec faults (no rate limit).
  {
    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(0);
    cfg.transports[0].max_body_bytes = 1024;
    cfg.admin_enabled = false;
    axle::Server srv(cfg);
    echo_route(srv);
    std::thread t([&] { srv.run(); });
    wait_up(srv);
    axle::Client cli("127.0.0.1", test_port(0));
    ck(cli.post("/echo", std::string(2000, 'x'), "application/octet-stream").status == 413,
       "413 body over limit");
    ck(cli.post("/echo", "{bad", "application/json").status == 400, "400 invalid JSON");
    ck(cli.post("/echo", "hi", "text/plain").status == 415, "415 unregistered codec");
    srv.stop();
    t.join();
  }

  // Server B: rate limit (tight).
  {
    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(1);
    cfg.admin_enabled = false;
    cfg.rate_limit_per_sec = 1;
    axle::Server srv(cfg);
    echo_route(srv);
    std::thread t([&] { srv.run(); });
    wait_up(srv);
    axle::Client cli("127.0.0.1", test_port(1));
    bool got429 = false;
    for (int i = 0; i < 8; ++i)
      if (cli.post("/echo", "{\"a\":1}", "application/json").status == 429) got429 = true;
    ck(got429, "429 rate limit");
    srv.stop();
    t.join();
  }

  std::printf("test_fault: %s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
