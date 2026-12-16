// SPDX-License-Identifier: Apache-2.0
// Axle generic host (plugin mode): loads business.so plugins listed in config
// "plugins", calls each plugin's axle_register(Server&, config), then runs. No dlclose
// (handler code stays resident). Library-mode users write their own main instead.
//
// Args: `axle_host --config <path>` or `axle_host <path>` (equivalent);
//   no arg => defaults. Unknown flag => exit 2 (never mistaken for a path).
// Config open/parse failure => clean exit 2 (no uncaught-exception terminate).
// systemd: when NOTIFY_SOCKET is set, auto-wire SystemdAgent (READY/WATCHDOG/
//   STOPPING) so Type=notify + WatchdogSec units work with no extra wiring.
// Plugins: strict_plugins (default true) => any load/symbol failure exits 3
//   (fail-fast under the supervisor); false => log + skip (lenient).
#include "axle/axle.h"
#include "axle/plugin.h"
#include "systemd/systemd_agent.h"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
// Returns false on a usage error (message printed). --help exits 0 directly.
bool parse_args(int argc, char** argv, std::string& cfg_path) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--config") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "[host] --config requires a path argument\n");
        return false;
      }
      cfg_path = argv[++i];
    } else if (a == "--help" || a == "-h") {
      std::printf("usage: axle_host [--config <path>] | [<path>]\n");
      std::exit(0);
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "[host] unknown flag: %s\n", a.c_str());
      return false;
    } else {
      cfg_path = a;  // positional config path (back-compat)
    }
  }
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  std::string cfg_path;
  if (!parse_args(argc, argv, cfg_path)) return 2;

  axle::Config cfg;
  try {
    cfg = cfg_path.empty() ? axle::Config::defaults() : axle::Config::load(cfg_path);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "[host] %s\n", e.what());
    return 2;  // fail-fast: clean exit, supervisor decides restart (no core dump)
  }

  axle::Server srv(cfg);

  // auto systemd notify/watchdog when running under systemd. Agent must
  // outlive srv.run(); heap-owned so its lifetime covers the whole run.
  std::unique_ptr<axle::SystemdAgent> agent;
  if (const char* ns = std::getenv("NOTIFY_SOCKET"); ns && *ns) {
    agent = std::make_unique<axle::SystemdAgent>();
    srv.platform(agent.get());
  }

  for (const auto& plugin : cfg.plugins) {
    const std::string& path = plugin.path;
#ifdef _WIN32
    HMODULE h = LoadLibraryA(path.c_str());
    if (!h) {
      std::fprintf(stderr, "[host] plugin load failed: %s\n", path.c_str());
      if (cfg.strict_plugins) return 3;
      continue;
    }
    auto reg = reinterpret_cast<axle::PluginRegisterFn>(
        reinterpret_cast<void*>(GetProcAddress(h, "axle_register")));
#else
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
      std::fprintf(stderr, "[host] plugin load failed: %s (%s)\n", path.c_str(), dlerror());
      if (cfg.strict_plugins) return 3;
      continue;
    }
    auto reg = reinterpret_cast<axle::PluginRegisterFn>(dlsym(h, "axle_register"));
#endif
    if (!reg) {
      std::fprintf(stderr, "[host] plugin missing axle_register: %s\n", path.c_str());
      if (cfg.strict_plugins) return 3;
      continue;
    }
    reg(srv, plugin.config);
    std::printf("[host] loaded plugin: %s\n", path.c_str());
    // intentionally no dlclose: plugin handler code must stay resident.
  }

  srv.run();
  return 0;
}
