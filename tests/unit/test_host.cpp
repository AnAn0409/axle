// SPDX-License-Identifier: Apache-2.0
// Host CLI contract + plugin fail-fast. Invokes the real axle_host
// binary (argv[1]) and checks exit codes for terminating cases:
//   --help=0; usage errors=2; config open failure=2 (clean, no terminate);
//   --config <p> == <p> (equivalence); strict bad plugin=3.
// The lenient (strict_plugins=false) "still serves other routes" path is covered
// by the CI host-systemd shell job (background host + curl + kill).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include "test_port.h"
#ifndef _WIN32
#include <sys/wait.h>
#endif

static int run_host(const std::string& host, const std::string& args) {
#ifdef _WIN32
  // cmd.exe /c strips the outer quote pair; wrap the whole command so the inner
  // quotes around the (possibly space-containing) exe path survive.
  std::string cmd = "\"\"" + host + "\" " + args + " >nul 2>&1\"";
  return std::system(cmd.c_str());
#else
  std::string cmd = "\"" + host + "\" " + args + " >/dev/null 2>&1";
  int ret = std::system(cmd.c_str());
  if (ret == -1) return -1;
  return WIFEXITED(ret) ? WEXITSTATUS(ret) : -1;
#endif
}

static void write_file(const std::string& path, const std::string& content) {
  std::ofstream f(path);
  f << content;
}

int main(int argc, char** argv) {
  if (argc < 2) { std::printf("usage: test_host <axle_host path>\n"); return 2; }
  std::string host = argv[1];
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };

  ck(run_host(host, "--help") == 0, "--help exits 0");
  ck(run_host(host, "--config") == 2, "--config without path exits 2");
  ck(run_host(host, "--bogus") == 2, "unknown flag exits 2 (not treated as path)");
  ck(run_host(host, "--config axle_no_such_cfg_xyz.json") == 2,
     "--config missing file exits 2 (clean, no terminate)");
  ck(run_host(host, "axle_no_such_cfg_xyz.json") == 2,
     "positional missing file exits 2 (equivalent to --config)");

  // strict bad plugin -> exit 3; both arg forms equivalent.
  std::string strict_cfg =
      "{\"transports\":[{\"bind\":\"127.0.0.1\",\"port\":" + std::to_string(test_port(0)) + "}],"
      "\"admin\":{\"enabled\":false},\"strict_plugins\":true,"
      "\"plugins\":[\"axle_no_such_plugin_xyz.so\"]}";
  write_file("axle_test_strict.json", strict_cfg);
  ck(run_host(host, "--config axle_test_strict.json") == 3,
     "strict plugin load failure exits 3");
  ck(run_host(host, "axle_test_strict.json") == 3,
     "positional == --config (strict failure exits 3)");
  std::remove("axle_test_strict.json");

  std::printf("test_host: %s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
