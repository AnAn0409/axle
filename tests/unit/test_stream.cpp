// SPDX-License-Identifier: Apache-2.0
// Streaming verification — data-plane file download. Response::file() hands the
// path to the engine, which mmap's it and serves it in chunks (flat memory).
// Range/206 (resumable download), Content-Range, 404 (missing file) and 416
// (unsatisfiable range) are decided by the HTTP engine. Uses httplib::Client
// directly: axle::Client has no per-request Range header, and the libcurl
// client's download/resume path is covered in test_client.
#include "axle/axle.h"
#include "test_port.h"
#include <httplib.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

static void wait_up(axle::Server& s) {
  for (int i = 0; i < 300 && !s.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };

  namespace fs = std::filesystem;
  const std::string content = "0123456789ABCDEFGHIJ";  // 20 bytes
  auto path = fs::temp_directory_path() / "axle_stream_test.bin";
  { std::ofstream f(path, std::ios::binary); f << content; }
  auto missing = fs::temp_directory_path() / "axle_stream_absent.bin";
  fs::remove(missing);  // ensure it does not exist -> 404

  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = test_port(0);
  cfg.admin_enabled = false;
  axle::Server srv(cfg);
  srv.get("/file", [&](const axle::Request&, axle::Response& res) {
    res.file(path.string(), "text/plain");
  });
  srv.get("/missing", [&](const axle::Request&, axle::Response& res) {
    res.file(missing.string(), "text/plain");
  });
  std::thread t([&] { srv.run(); });
  wait_up(srv);

  httplib::Client cli("127.0.0.1", test_port(0));
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(5, 0);

  // 1. full download -> 200 + whole body + Content-Length
  {
    auto r = cli.Get("/file");
    ck(r && r->status == 200, "full GET -> 200");
    ck(r && r->body == content, "full GET -> whole body");
    ck(r && r->get_header_value("Content-Length") == "20", "full GET -> Content-Length=20");
  }
  // 2. first five bytes -> 206 + partial body + Content-Range
  {
    auto r = cli.Get("/file", httplib::Headers{{"Range", "bytes=0-4"}});
    ck(r && r->status == 206, "Range bytes=0-4 -> 206");
    ck(r && r->body == "01234", "Range bytes=0-4 -> partial body");
    ck(r && r->get_header_value("Content-Range") == "bytes 0-4/20",
       "Range bytes=0-4 -> Content-Range bytes 0-4/20");
  }
  // 3. open-ended range -> 206 + tail (this is what resume relies on)
  {
    auto r = cli.Get("/file", httplib::Headers{{"Range", "bytes=10-"}});
    ck(r && r->status == 206, "Range bytes=10- -> 206");
    ck(r && r->body == "ABCDEFGHIJ", "Range bytes=10- -> tail body");
  }
  // 4. missing file -> 404 (engine open failure, not a handler error)
  {
    auto r = cli.Get("/missing");
    ck(r && r->status == 404, "missing file -> 404");
  }
  // 5. unsatisfiable range -> 416
  {
    auto r = cli.Get("/file", httplib::Headers{{"Range", "bytes=100-200"}});
    ck(r && r->status == 416, "unsatisfiable range -> 416");
  }

  srv.stop();
  t.join();
  fs::remove(path);
  std::printf("test_stream: %d failure(s)\n", fail);
  return fail;
}
