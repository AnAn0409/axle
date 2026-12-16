// SPDX-License-Identifier: Apache-2.0
// Test fixture: gives the generic axle_host a /stall route so systemd_test.sh can
// induce an executor stall and verify watchdog restart (host-mode systemd test).
#include <axle/plugin.h>
#include <chrono>
#include <thread>

AXLE_PLUGIN {
  (void)config;  // this fixture takes no business config
  srv.get("/state", [](const axle::Request&, axle::Response& res) {
    res.json({{"status", "ok"}});
  });
  srv.get("/stall", [&srv](const axle::Request&, axle::Response& res) {
    srv.executor("stall").post([] {
      std::this_thread::sleep_for(std::chrono::seconds(3600));  // never completes
    });
    res.json({{"stalling", true}});
  });
}
