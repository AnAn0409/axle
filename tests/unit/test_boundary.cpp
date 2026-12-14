// SPDX-License-Identifier: Apache-2.0
// Boundary-path verification: handler throw -> 500 + alive;
// port-occupied startup -> throws (no fake start); concurrent overload -> survives,
// bounded (workers/backlog cap), server still serves afterward.
#include "axle/axle.h"
#include "test_port.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

static void wait_up(axle::Server& s) {
  for (int i = 0; i < 300 && !s.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };

  // 1. sync handler throw -> 500, server alive
  {
    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(0); cfg.admin_enabled = false;
    axle::Server srv(cfg);
    srv.get("/boom", [](const axle::Request&, axle::Response&) {
      throw std::runtime_error("handler boom");
    });
    srv.get("/ok", [](const axle::Request&, axle::Response& r) { r.text("ok"); });
    std::thread t([&] { srv.run(); });
    wait_up(srv);
    axle::Client cli("127.0.0.1", test_port(0));
    ck(cli.get("/boom").status == 500, "handler throw -> 500");
    ck(cli.get("/ok").status == 200, "server alive after handler throw");
    srv.stop(); t.join();
  }

  // 2. port-occupied startup -> throws (no fake start). Linux only: httplib uses
  // SO_REUSEPORT, so a second axle Server would co-bind; occupy with a raw socket
  // WITHOUT reuse options so httplib's reuse-bind fails -> listen retry -> throw.
#ifndef _WIN32
  {
    int blocker = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(test_port(1));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ck(::bind(blocker, (sockaddr*)&a, sizeof(a)) == 0, "blocker bind");
    ::listen(blocker, 1);

    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(1); cfg.admin_enabled = false;
    axle::Server s2(cfg);
    std::exception_ptr ep;
    std::thread t2([&] { try { s2.run(); } catch (...) { ep = std::current_exception(); } });
    t2.join();
    ck(ep != nullptr, "port-occupied startup throws (no fake start)");
    ::close(blocker);
  }
#endif

  // 3. concurrent overload -> bounded, server survives
  {
    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(2); cfg.transports[0].workers = 4;
    cfg.transports[0].backlog = 4; cfg.admin_enabled = false;
    axle::Server srv(cfg);
    srv.get("/slow", [](const axle::Request&, axle::Response& r) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      r.text("ok");
    });
    std::thread t([&] { srv.run(); });
    wait_up(srv);
    std::atomic<int> done{0}, ok{0};
    std::vector<std::thread> clients;
    for (int i = 0; i < 40; ++i)
      clients.emplace_back([&] {
        axle::Client c("127.0.0.1", test_port(2));
        c.set_timeout_ms(3000);
        auto r = c.get("/slow");
        done.fetch_add(1);
        if (r.status == 200) ok.fetch_add(1);
      });
    for (auto& c : clients) c.join();
    ck(done.load() == 40, "all overload clients completed");
    std::printf("overload: ok=%d/40 (some refused under cap is expected)\n", ok.load());
    axle::Client c("127.0.0.1", test_port(2));
    ck(c.get("/slow").status == 200, "server alive after overload");
    srv.stop(); t.join();
  }

  std::printf("test_boundary: %s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
