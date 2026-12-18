// SPDX-License-Identifier: Apache-2.0
// Axle client integration test (libcurl transport): unary get/post/idempotency,
// EventSource SSE, plus the data plane — get_stream, download, resumable
// download (Range/206) and the per-call latency metric.
#include "axle/axle.h"
#include "test_port.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

int main() {
  int fail = 0;
  auto ck = [&](bool c, const char* m) { if (!c) { std::printf("FAIL %s\n", m); ++fail; } };

  axle::Config cfg = axle::Config::defaults();
  cfg.transports[0].port = test_port(0);
  cfg.admin_enabled = false;
  axle::Server srv(cfg);
  srv.get("/state", [](const axle::Request&, axle::Response& r) { r.json({{"status", "ok"}}); });
  srv.post("/echo", [](const axle::Request& req, axle::Response& r) { r.json({{"got", req.body}}); });
  srv.sse("/stream", [&srv](const axle::Request&, axle::SseStream s) {
    srv.executor("s").post([s]() mutable {
      for (int i = 0; i < 3; ++i) {
        s.send(axle::EventClass::Progress, "tick", "{\"i\":" + std::to_string(i) + "}");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      s.send(axle::EventClass::Result, "done", "{}");
      s.close();
    });
  });

  srv.get("/rid", [](const axle::Request& req, axle::Response& res) {
    res.json({{"rid", req.ctx.rid()}});
  });

  // Data-plane artifact: a file served via Response::file (Range/206 capable).
  namespace fs = std::filesystem;
  const std::string payload = "0123456789ABCDEFGHIJ";  // 20 bytes
  auto src = fs::temp_directory_path() / "axle_client_src.bin";
  { std::ofstream f(src, std::ios::binary); f << payload; }
  srv.get("/dl", [&](const axle::Request&, axle::Response& res) {
    res.file(src.string(), "text/plain");
  });
  srv.get("/redir", [](const axle::Request&, axle::Response& res) {
    res.status(302).header("Location", "/dl");
  });
  srv.get("/echo-demo", [](const axle::Request& req, axle::Response& res) {
    res.text(req.header("X-Demo"));
  });

  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ck(srv.is_running(), "server running");

  axle::Client cli("127.0.0.1", test_port(0));
  auto g = cli.get("/state");
  ck(g.status == 200, "client get 200");
  ck(g.body.find("ok") != std::string::npos, "client get body");
  auto p = cli.post("/echo", "{\"x\":1}");
  ck(p.status == 200, "client post 200");
  ck(p.body.find("got") != std::string::npos, "client post body");
  cli.set_idempotency_key("abc-123");
  auto g2 = cli.get("/state", 2);
  ck(g2.status == 200, "client idempotency+retry get");
  auto g404 = cli.get("/nope");
  ck(g404.status == 404, "client 404 not retried");

  std::atomic<int> events{0};
  std::atomic<bool> got_done{false};
  axle::EventSource es("127.0.0.1", test_port(0), "/stream");
  es.on_event([&](const std::string& ev, const std::string&, const std::string&) {
    events.fetch_add(1);
    if (ev == "done") got_done.store(true);
  });
  es.start();
  for (int i = 0; i < 300 && !got_done.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  es.stop();
  ck(events.load() >= 4, "eventsource received >=4 events");
  ck(got_done.load(), "eventsource done event");

  axle::Client cli2("127.0.0.1", test_port(0));
  cli2.set_request_id("trace-123");
  auto rr = cli2.get("/rid");
  ck(rr.status == 200 && rr.body.find("trace-123") != std::string::npos,
     "trace propagation X-Request-ID");
  auto e404 = cli2.get("/nope");
  ck(e404.status == 404 && e404.body.find("trace-123") != std::string::npos,
     "error body carries request_id");

  auto read_file = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };

  // get_stream: body delivered chunk by chunk, never fully buffered into Result.
  {
    std::string acc;
    uint64_t seen_total = 0;
    auto sr = cli.get_stream("/dl", [&](std::string_view c, uint64_t, uint64_t total) {
      acc.append(c);
      seen_total = total;
      return true;
    });
    ck(sr.status == 200 && acc == payload, "get_stream delivers full body via Receiver");
    ck(sr.bytes == payload.size(), "get_stream counts received bytes");
    ck(sr.body.empty(), "get_stream leaves Result.body empty");
    ck(seen_total == payload.size(), "get_stream reports total size from Content-Length");
  }
  // download: whole file written to disk.
  {
    auto dest = fs::temp_directory_path() / "axle_client_out.bin";
    fs::remove(dest);
    auto dr = cli.download("/dl", dest.string());
    ck(dr.status == 200, "download -> 200");
    ck(read_file(dest) == payload, "download wrote the full file");
    fs::remove(dest);
  }
  // resumable download: a partial file + opts.resume sends Range and appends the
  // 206 remainder, completing the file without re-fetching the head.
  {
    auto dest = fs::temp_directory_path() / "axle_client_resume.bin";
    { std::ofstream f(dest, std::ios::binary); f << payload.substr(0, 8); }  // "01234567"
    axle::CallOpts opts;
    opts.resume = true;
    auto rr = cli.download("/dl", dest.string(), opts);
    ck(rr.status == 206, "resume -> 206 partial content");
    ck(read_file(dest) == payload, "resume completed the file");
    ck(rr.bytes == payload.size() - 8, "resume transferred only the missing tail");
    // Content-Range is visible (case-insensitive) so a caller can confirm the span.
    auto cr = rr.headers.find("content-range");
    ck(cr != rr.headers.end() && cr->second == "bytes 8-19/20",
       "resume exposes Content-Range bytes 8-19/20");
    fs::remove(dest);
  }
  // If-Range guards a resume against the file changing underneath it: a matching
  // ETag resumes (206); a stale one makes the server send the whole file (200),
  // which the client writes fresh rather than splicing onto the old partial.
  {
    auto dest = fs::temp_directory_path() / "axle_client_ifr.bin";
    fs::remove(dest);
    auto full = cli.download("/dl", dest.string());  // capture the server's ETag
    auto etag = full.headers.find("etag");
    ck(etag != full.headers.end() && etag->second.size() > 2 && etag->second.front() == '"',
       "file response carries a quoted ETag");
    { std::ofstream f(dest, std::ios::binary | std::ios::trunc); f << payload.substr(0, 8); }
    axle::CallOpts match;
    match.resume = true;
    match.if_range = etag->second;
    auto rok = cli.download("/dl", dest.string(), match);
    ck(rok.status == 206 && read_file(dest) == payload, "If-Range match -> 206 resume completes");
    { std::ofstream f(dest, std::ios::binary | std::ios::trunc); f << payload.substr(0, 8); }
    axle::CallOpts stale;
    stale.resume = true;
    stale.if_range = "\"deadbeef-0\"";  // does not match the current file
    auto rbad = cli.download("/dl", dest.string(), stale);
    ck(rbad.status == 200 && read_file(dest) == payload, "If-Range stale -> 200 full restart");
    fs::remove(dest);
  }
  // follow: a 302 is returned as-is unless CallOpts.follow opts into redirects
  {
    std::string body;
    auto sink = [&](std::string_view c, uint64_t, uint64_t) { body.append(c); return true; };
    axle::CallOpts plain;
    auto r1 = cli.get_stream("/redir", sink, plain);
    ck(r1.status == 302, "redirect not followed by default -> 302");
    body.clear();
    axle::CallOpts following;
    following.follow = true;
    auto r2 = cli.get_stream("/redir", sink, following);
    ck(r2.status == 200 && body == payload, "follow=true -> follows the 302 to the file");
  }
  // response body cap: over the limit aborts (status 0 + error); under it is normal
  {
    axle::Client capped("127.0.0.1", test_port(0));
    capped.set_max_response_bytes(10);  // /dl serves 20 bytes
    auto over = capped.get("/dl");
    ck(over.status == 0 && over.error.find("exceeds") != std::string::npos,
       "unary body over the cap -> status 0 + error");
    auto sover = capped.get_stream("/dl", [](std::string_view, uint64_t, uint64_t) { return true; });
    ck(sover.status == 0 && sover.error.find("exceeds") != std::string::npos,
       "stream body over the cap -> aborted");
    capped.set_max_response_bytes(1000);
    auto under = capped.get("/dl");
    ck(under.status == 200 && under.body.size() == payload.size(), "under the cap -> normal 200");
  }
  // response headers are exposed on every Result, looked up case-insensitively
  {
    ck(g.headers.count("content-type") == 1, "Result.headers has Content-Type");
    auto it = g.headers.find("CONTENT-TYPE");
    ck(it != g.headers.end() && it->second.find("application/json") != std::string::npos,
       "header lookup is case-insensitive, value intact");
  }
  // default headers (every call) and per-call CallOpts.headers both reach the server
  {
    axle::Client c2("127.0.0.1", test_port(0));
    c2.set_default_headers({"X-Demo: from-default"});
    auto eh = c2.get("/echo-demo");
    ck(eh.status == 200 && eh.body == "from-default", "set_default_headers sent on a unary call");

    axle::Client c3("127.0.0.1", test_port(0));
    std::string got;
    axle::CallOpts o;
    o.headers = {"X-Demo: from-call"};
    c3.get_stream("/echo-demo",
                  [&](std::string_view c, uint64_t, uint64_t) { got.append(c); return true; }, o);
    ck(got == "from-call", "CallOpts.headers sent on a streaming call");
  }
  // latency metric: Result.elapsed_ms is populated and the callback fires per call.
  {
    ck(g.elapsed_ms > 0.0, "unary Result reports elapsed_ms");
    std::atomic<int> fired{0};
    axle::Client cli3("127.0.0.1", test_port(0));
    cli3.set_metrics_callback([&](const axle::Client::Metric& m) {
      if (m.method == "GET" && m.status == 200 && m.elapsed_ms > 0.0 && m.ok) fired.fetch_add(1);
    });
    cli3.get("/state");
    ck(fired.load() == 1, "metrics callback fired once with latency");
  }

  fs::remove(src);
  srv.stop();
  t.join();
  std::printf("test_client: %s (events=%d)\n", fail ? "FAIL" : "OK", events.load());
  return fail ? 1 : 0;
}
