// SPDX-License-Identifier: Apache-2.0
// lamps_client — a runnable axle::Client demo against the lamps_service example.
// Exercises both planes: control-plane unary GET/POST, data-plane streaming and
// resumable download (Range/206 + If-Range), an SSE EventSource, and the
// per-call latency metric.
//
// Start the service first (see examples/lamps_service), then:
//   ./lamps_client [host] [port]      (default 127.0.0.1 18080)
#include <axle/axle.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

namespace {

void rule(const char* title) { std::printf("\n=== %s ===\n", title); }

std::string read_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
  const std::string host = argc > 1 ? argv[1] : "127.0.0.1";
  const int port = argc > 2 ? std::atoi(argv[2]) : 18080;
  namespace fs = std::filesystem;

  axle::Client cli(host, port);
  // The lamps service protects every route except /health and /lamps/events.
  cli.set_default_headers({"Authorization: Bearer lamp-secret"});
  cli.set_request_id("demo-trace-1");  // propagated as X-Request-ID
  // The framework reports one metric per call; here we just print it.
  cli.set_metrics_callback([](const axle::Client::Metric& m) {
    std::printf("    [metric] %s %s -> %d in %.2f ms (%llu bytes)\n", m.method.c_str(),
                m.path.c_str(), m.status, m.elapsed_ms, static_cast<unsigned long long>(m.bytes));
  });

  // --- control plane: unary GET / POST ---
  rule("control plane: unary GET /lamps/1");
  auto g = cli.get("/lamps/1");
  std::printf("  status=%d body=%s\n", g.status, g.body.c_str());

  rule("control plane: unary POST /lamps/open");
  auto p = cli.post("/lamps/open", R"({"ids":[1,2]})", "application/json");
  std::printf("  status=%d body=%s\n", p.status, p.body.c_str());

  // --- data plane: streaming (constant memory, chunk by chunk) ---
  rule("data plane: get_stream /logs/lamp-1.log/content");
  std::size_t chunks = 0;
  auto s = cli.get_stream("/logs/lamp-1.log/content",
                          [&](std::string_view c, uint64_t got, uint64_t total) {
                            ++chunks;
                            std::printf("  chunk %zu (%llu/%llu bytes): %.*s", chunks,
                                        static_cast<unsigned long long>(got),
                                        static_cast<unsigned long long>(total),
                                        static_cast<int>(c.size()), c.data());
                            return true;  // return false to abort the transfer
                          });
  std::printf("  -> status=%d, %zu chunk(s), %llu bytes total\n", s.status, chunks,
              static_cast<unsigned long long>(s.bytes));

  // --- data plane: download, then resume the second half via Range/206 ---
  auto dest = fs::temp_directory_path() / "lamps_client_download.log";
  fs::remove(dest);

  rule("data plane: download (full)");
  auto d = cli.download("/logs/lamp-1.log/content", dest.string());
  // The server stamps an ETag; keep it to guard the resume with If-Range below.
  auto etag = d.headers.find("etag");
  const std::string saved_etag = etag != d.headers.end() ? etag->second : "";
  std::printf("  status=%d, %llu bytes -> %s (ETag %s)\n", d.status,
              static_cast<unsigned long long>(d.bytes), dest.string().c_str(), saved_etag.c_str());

  rule("data plane: resume (truncate to half, continue with Range + If-Range)");
  const std::string full = read_file(dest);
  {
    std::ofstream f(dest, std::ios::binary | std::ios::trunc);
    f << full.substr(0, full.size() / 2);
  }
  std::printf("  truncated to %zu of %zu bytes; resuming...\n", full.size() / 2, full.size());
  axle::CallOpts resume;
  resume.resume = true;
  resume.if_range = saved_etag;  // server sends 206 only if the file is unchanged
  auto r = cli.download("/logs/lamp-1.log/content", dest.string(), resume);
  std::printf("  status=%d, %llu bytes this call; file complete: %s\n", r.status,
              static_cast<unsigned long long>(r.bytes), read_file(dest) == full ? "yes" : "NO");

  // --- control plane: SSE (auth-exempt; auto-reconnect + Last-Event-ID) ---
  rule("control plane: EventSource /lamps/events (listening 3s)");
  axle::EventSource es(host, port, "/lamps/events");
  int events = 0;
  es.on_event([&](const std::string& ev, const std::string& data, const std::string& id) {
    ++events;
    std::printf("  event #%d type=%s id=%s data=%s\n", events, ev.c_str(), id.c_str(),
                data.c_str());
  });
  es.start();
  std::this_thread::sleep_for(std::chrono::seconds(3));
  es.stop();
  std::printf("  received %d event(s)\n", events);

  fs::remove(dest);
  std::printf("\ndone.\n");
  return 0;
}
