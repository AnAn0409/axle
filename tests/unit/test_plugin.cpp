// SPDX-License-Identifier: Apache-2.0
// Plugin-mode integration test: dlopen the business plugin, call axle_register on a
// Server, verify its routes serve via a client. Plugin path passed as argv[1].
#include "axle/axle.h"
#include "axle/plugin.h"
#include "test_port.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

int main(int argc, char** argv) {
  if (argc < 2) { std::printf("usage: test_plugin <plugin-path>\n"); return 1; }

  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = test_port(0);
  cfg.admin_enabled = false;
  axle::Server srv(cfg);

#ifdef _WIN32
  HMODULE h = LoadLibraryA(argv[1]);
  if (!h) { std::printf("FAIL: LoadLibrary %s\n", argv[1]); return 1; }
  auto reg = reinterpret_cast<axle::PluginRegisterFn>(
      reinterpret_cast<void*>(GetProcAddress(h, "axle_register")));
#else
  void* h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!h) { std::printf("FAIL: dlopen %s (%s)\n", argv[1], dlerror()); return 1; }
  auto reg = reinterpret_cast<axle::PluginRegisterFn>(dlsym(h, "axle_register"));
#endif
  if (!reg) { std::printf("FAIL: plugin missing axle_register\n"); return 1; }
  reg(srv, nlohmann::json::object());

  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

  axle::Client cli("127.0.0.1", test_port(0));
  auto r = cli.get("/health");                          // extend-hook special endpoint (auth-exempt)
  bool ok = r.status == 200 && r.body.find("lamps_on") != std::string::npos;
  auto denied = cli.post("/lamps/open", "{\"ids\":[1]}", "application/json");  // no token -> 401
  ok = ok && denied.status == 401;                       // extend-hook auth middleware

  srv.stop();
  t.join();
  std::printf("test_plugin: %s\n", ok ? "OK" : "FAIL");
  return ok ? 0 : 1;
}
