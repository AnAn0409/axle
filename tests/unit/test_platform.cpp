// SPDX-License-Identifier: Apache-2.0
// Platform adapter contract smoke (null + systemd). Full behavioral equivalence
// across adapters is exercised under a real supervisor in soak.
#include "null/null_agent.h"
#include "systemd/systemd_agent.h"
#include "axle/axle.h"
#include "test_port.h"
#include <chrono>
#include <cstdio>
#include <thread>

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };

  axle::NullAgent n;
  ck(n.watchdog_interval().count() == 0, "null watchdog disabled");
  ck(!n.capabilities().watchdog, "null no watchdog cap");
  ck(!n.capabilities().suspend_resume, "null no suspend cap");
  n.notify_ready();
  n.notify_stopping();
  axle::HealthSnapshot h;
  n.report_health(h);

  axle::SystemdAgent s;  // no NOTIFY_SOCKET in test env => send is a no-op
  s.notify_ready();
  s.notify_stopping();
  h.healthy = true;
  s.report_health(h);
  h.healthy = false;
  s.report_health(h);  // unhealthy => no feed
  ck(s.watchdog_interval().count() >= 0, "systemd watchdog interval sane");

  // Watchdog wiring: Server + agent runs and stops cleanly (notify_ready/stopping).
  {
    axle::Config cfg = axle::Config::defaults();
    cfg.transports[0].port = test_port(0);
    cfg.admin_enabled = false;
    axle::NullAgent agent;
    axle::Server srv(cfg);
    srv.platform(&agent);
    srv.get("/x", [](const axle::Request&, axle::Response& r) { r.text("ok"); });
    std::thread t([&] { srv.run(); });
    for (int i = 0; i < 300 && !srv.is_running(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ck(srv.is_running(), "server running with agent");
    srv.stop();
    t.join();
    ck(!srv.is_running(), "server stopped with agent");
  }

  std::printf("test_platform: %s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
