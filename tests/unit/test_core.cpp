// SPDX-License-Identifier: Apache-2.0
// Axle unit tests — lightweight assert-based (no external test dep).
#include "axle/axle.h"
#include "test_port.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      ++g_failures;                                                       \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                     \
  } while (0)

using namespace axle;

struct DemoBody { int x; std::string s; };
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DemoBody, x, s)

static void test_status() {
  CHECK(http_status(Code::kOk) == 200);
  CHECK(http_status(Code::kInvalidArgument) == 400);
  CHECK(http_status(Code::kUnauthenticated) == 401);
  CHECK(http_status(Code::kPermissionDenied) == 403);
  CHECK(http_status(Code::kNotFound) == 404);
  CHECK(http_status(Code::kAlreadyExists) == 409);
  CHECK(http_status(Code::kFailedPrecondition) == 409);
  CHECK(http_status(Code::kResourceExhausted) == 503);
  CHECK(http_status(Code::kDeadlineExceeded) == 504);
  CHECK(http_status(Code::kNotImplemented) == 501);
  CHECK(http_status(Code::kUnavailable) == 503);
  CHECK(http_status(Code::kInternal) == 500);
  CHECK(http_status(Code::kPayloadTooLarge) == 413);
  CHECK(http_status(Code::kUnsupportedMediaType) == 415);
  CHECK(http_status(Code::kNotAcceptable) == 406);
  CHECK(http_status(Code::kCanceled) == 0);  // no wire response
}

static void test_router() {
  Router r;
  r.add("GET", "/ops/{id}", [](const Request&, Response&) {});
  r.add("GET", "/entities/{e}/areas/{a}", [](const Request&, Response&) {});
  r.add("POST", "/ops/{id}", [](const Request&, Response&) {});

  auto m = r.match("GET", "/ops/42");
  CHECK(m.route != nullptr);
  CHECK(m.params["id"] == "42");

  auto mm = r.match("GET", "/entities/e1/areas/a2");
  CHECK(mm.route != nullptr);
  CHECK(mm.params["e"] == "e1" && mm.params["a"] == "a2");

  auto m405 = r.match("DELETE", "/ops/42");  // path hit, method mismatch
  CHECK(m405.route == nullptr);
  CHECK(m405.path_hit);
  CHECK(m405.allow.find("GET") != std::string::npos);
  CHECK(m405.allow.find("POST") != std::string::npos);

  auto m404 = r.match("GET", "/nope");
  CHECK(m404.route == nullptr && !m404.path_hit);

  auto mseg = r.match("GET", "/ops/a/b");  // segment count mismatch
  CHECK(mseg.route == nullptr && !mseg.path_hit);
}

static void test_codec() {
  CodecRegistry reg;
  reg.add(make_json_codec());
  reg.set_default("json");
  CHECK(reg.find("application/json") != nullptr);
  CHECK(reg.find("text/plain") == nullptr);
  CHECK(reg.default_codec() != nullptr);
  ICodec* j = reg.find("application/json");
  CHECK(j->validate("").ok());
  CHECK(j->validate(R"({"a":1})").ok());
  CHECK(j->validate("{bad}").code == Code::kInvalidArgument);
}

static void test_request() {
  Request req;
  req.raw_query = "a=1&b=2&flag";
  CHECK(req.query("a") == "1");
  CHECK(req.query("b") == "2");
  CHECK(req.query("flag") == "");
  CHECK(req.query("missing") == "");
  req.params["id"] = "7";
  CHECK(req.param("id") == "7");
  CHECK(req.param("nope") == "");
  req.headers.emplace("Content-Type", "application/json");
  CHECK(req.header("content-type") == "application/json");  // case-insensitive
  CHECK(req.header("X-Missing") == "");
}

static void test_response() {
  Response res;
  res.json({{"status", "ok"}});
  CHECK(res.status_code() == 200);
  CHECK(res.content_type() == "application/json");
  CHECK(res.body_str().find("ok") != std::string::npos);
  Response e;
  e.error(Status(Code::kNotFound));
  CHECK(e.status_code() == 404);
  Response c;
  c.error(Status(Code::kCanceled));
  CHECK(c.status_code() == 0);
}

static std::string write_tmp(const std::string& name, const std::string& content) {
  auto p = std::filesystem::temp_directory_path() / name;
  std::ofstream f(p);
  f << content;
  f.close();
  return p.string();
}

static bool throws_on_load(const std::string& path) {
  try { Config::load(path); return false; } catch (const std::exception&) { return true; }
}

static void test_config() {
  auto d = Config::defaults();
  CHECK(d.transports.size() == 1);
  CHECK(d.transports[0].workers == 32);

  CHECK(throws_on_load("nonexistent_axle_cfg.json"));

  auto ok = write_tmp("axle_ok.json",
      R"({"schema_version":1,"transports":[{"id":"s","type":"http1","bind":"127.0.0.1","port":9000,"workers":8}]})");
  auto c = Config::load(ok);
  CHECK(c.transports.size() == 1);
  CHECK(c.transports[0].port == 9000);
  CHECK(c.transports[0].workers == 8);

  auto comments = write_tmp("axle_comments.json",
      R"({ // comment
        "schema_version":1, "transports":[{"type":"http1","port":9100}] })");
  CHECK(Config::load(comments).transports[0].port == 9100);

  CHECK(throws_on_load(write_tmp("axle_badver.json", R"({"schema_version":2})")));
  CHECK(throws_on_load(write_tmp("axle_badworkers.json",
      R"({"transports":[{"type":"http1","workers":0}]})")));
  CHECK(throws_on_load(write_tmp("axle_badtype.json",
      R"({"transports":[{"type":"carrier_pigeon"}]})")));

  // plugins: a bare path string, an inline config object, and an external
  // config_file (resolved relative to the axle.json directory).
  write_tmp("axle_biz.config.json", R"({"log_path":"/var/log/x","charset":"ascii"})");
  auto plug = write_tmp("axle_plugins.json",
      R"({"plugins":["a.so", {"path":"b.so","config":{"k":"v"}},
                       {"path":"c.so","config_file":"axle_biz.config.json"}]})");
  auto pc = Config::load(plug);
  CHECK(pc.plugins.size() == 3);
  CHECK(pc.plugins[0].path == "a.so" && pc.plugins[0].config.empty());
  CHECK(pc.plugins[1].config.value("k", "") == "v");
  CHECK(pc.plugins[2].config.value("charset", "") == "ascii");  // loaded from config_file
  CHECK(throws_on_load(write_tmp("axle_badcfgfile.json",
      R"({"plugins":[{"path":"d.so","config_file":"missing_xyz.json"}]})")));

  for (const auto& n : {"axle_ok.json", "axle_comments.json", "axle_badver.json",
                        "axle_badworkers.json", "axle_badtype.json", "axle_biz.config.json",
                        "axle_plugins.json", "axle_badcfgfile.json"})
    std::filesystem::remove(std::filesystem::temp_directory_path() / n);
}

static void test_executor() {
  auto ex = Executor::make("t", 2, 8);
  CHECK(ex.name() == "t");
  std::atomic<int> ran{0};
  for (int i = 0; i < 4; ++i) CHECK(ex.post([&] { ran.fetch_add(1); }));
  for (int i = 0; i < 400 && ran.load() < 4; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(ran.load() == 4);

  // bounded queue: 1 thread occupied + queue cap 2 -> 3rd extra rejected
  auto ex2 = Executor::make("b", 1, 2);
  std::atomic<bool> started{false}, block{true};
  ex2.post([&] {
    started.store(true);
    while (block.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  for (int i = 0; i < 400 && !started.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(started.load());
  CHECK(ex2.post([] {}));
  CHECK(ex2.post([] {}));
  CHECK(!ex2.post([] {}));  // queue full
  block.store(false);
  // exception in a task must not kill the worker/process
  auto ex3 = Executor::make("e", 1, 4);
  std::atomic<bool> after{false};
  ex3.post([] { throw std::runtime_error("boom"); });
  ex3.post([&] { after.store(true); });
  for (int i = 0; i < 200 && !after.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(after.load());
}

static void test_completion() {
  Completion c;
  CHECK(!c.finished());
  CHECK(!c.wait_for(10));  // times out, not finished
  c.Finish(Status(Code::kOk));
  CHECK(c.finished());
  CHECK(c.wait_for(10));
  c.Finish(Status(Code::kInternal));  // late Finish discarded (first-wins)
  CHECK(c.status().code == Code::kOk);
}

static void test_sse() {
  auto s = SseStream::make(4, 1000);
  CHECK(s.alive());
  CHECK(s.send(EventClass::Progress, "p", "1") == SendResult::Ok);
  CHECK(s.send(EventClass::Result, "r", "done") == SendResult::Ok);
  s.close();
  CHECK(!s.alive());
  CHECK(s.send(EventClass::Progress, "p", "2") == SendResult::Canceled);  // late send

  // Result never silently lost: queue full of non-progress -> close -> Canceled
  auto s2 = SseStream::make(2, 1000);
  CHECK(s2.send(EventClass::StateChanged, "s", "a") == SendResult::Ok);
  CHECK(s2.send(EventClass::StateChanged, "s", "b") == SendResult::Ok);
  CHECK(s2.send(EventClass::Result, "r", "c") == SendResult::Canceled);
  CHECK(!s2.alive());

  // Progress coalesces when full
  auto s3 = SseStream::make(2, 1000);
  s3.send(EventClass::Progress, "p", "1");
  s3.send(EventClass::Progress, "p", "2");
  CHECK(s3.send(EventClass::Progress, "p", "3") == SendResult::Ok);
  CHECK(s3.alive());

  // StateChanged survives ahead of progress (drops a progress to make room)
  auto s4 = SseStream::make(2, 1000);
  s4.send(EventClass::Progress, "p", "1");
  s4.send(EventClass::Progress, "p", "2");
  CHECK(s4.send(EventClass::StateChanged, "s", "x") == SendResult::Ok);
}

static void test_ctx() {
  Ctx c;
  CHECK(!c.rid().empty());
  CHECK(!c.cancelled());
  CHECK(!c.has_deadline());
  CHECK(c.remaining_ms() == INT64_MAX);
  c.cancel();
  CHECK(c.cancelled());

  // parent cancel cascades to child
  Ctx p;
  auto child = p.child_with_timeout(5000);
  CHECK(child.has_deadline());
  CHECK(child.remaining_ms() <= 5000 && child.remaining_ms() > 4000);
  CHECK(!child.cancelled());
  p.cancel();
  CHECK(child.cancelled());

  // child cancel does NOT affect parent
  Ctx p2;
  auto ch2 = p2.child_with_timeout(5000);
  ch2.cancel();
  CHECK(ch2.cancelled());
  CHECK(!p2.cancelled());

  // deadline inheritance: min(parent, now+ms)
  Ctx p3;
  auto short_dl = p3.child_with_timeout(50);
  auto ch3 = short_dl.child_with_timeout(5000);
  CHECK(ch3.remaining_ms() <= 50);

  // lost-wakeup guard: parent already cancelled before child registered
  Ctx p4;
  p4.cancel();
  auto ch4 = p4.child_with_timeout(5000);
  CHECK(ch4.cancelled());

  // generation end: after end(), self + children cancelled
  Ctx p5;
  auto ch5 = p5.child_with_timeout(5000);
  p5.end();
  CHECK(p5.cancelled());
  CHECK(ch5.cancelled());

  // deadline expiry
  Ctx p6;
  auto ch6 = p6.child_with_timeout(1);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(ch6.cancelled());
}

static void test_drain() {
  Config cfg = Config::defaults();
  cfg.transports[0].port = test_port(0);
  cfg.admin_enabled = false;
  cfg.drain_timeout_ms = 1000;
  Server srv(cfg);
  srv.get("/x", [](const Request&, Response& res) { res.text("ok"); });
  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(srv.is_running());
  srv.stop();        // signal handler does the same
  t.join();          // run() returns after bounded drain
  CHECK(!srv.is_running());
}

static void test_stall() {
  auto ex = Executor::make("s", 1, 4);
  CHECK(!ex.stalled(50));  // idle -> not stalled
  std::atomic<bool> block{true};
  ex.post([&] {
    while (block.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  CHECK(ex.stalled(50));  // running task, no completion > 50ms -> stalled
  block.store(false);
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  CHECK(!ex.stalled(50));  // completed -> not stalled
}

static void test_admin() {
  Config cfg = Config::defaults();
  cfg.transports[0].port = test_port(1);
  cfg.admin_port = test_port(2);  // separate admin transport
  Server srv(cfg);
  srv.get("/x", [](const Request&, Response& r) { r.text("ok"); });
  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(srv.is_running());
  srv.stop();
  t.join();  // admin thread must join cleanly
  CHECK(!srv.is_running());
}

static void test_lifecycle() {
  Config cfg = Config::defaults();
  cfg.transports[0].port = test_port(3);
  cfg.admin_enabled = false;
  std::vector<std::string> order;
  std::mutex mu;
  auto rec = [&](const char* s) { std::lock_guard<std::mutex> lk(mu); order.push_back(s); };
  Server srv(cfg);
  srv.on_start([&] { rec("start"); });
  srv.on_drain([&] { rec("drain"); });
  srv.on_unload([&] { rec("unload"); });
  srv.get("/x", [](const Request&, Response& r) { r.text("ok"); });
  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(srv.is_running());
  srv.stop();
  t.join();
  std::lock_guard<std::mutex> lk(mu);
  CHECK(order.size() == 3);
  if (order.size() == 3) {
    CHECK(order[0] == "start");
    CHECK(order[1] == "drain");
    CHECK(order[2] == "unload");
  }
}

static void test_filter() {
  auto cidr = make_cidr_filter({"127.0.0.1/32", "10.0.0.0/8"});
  Request r;
  Response res;
  r.peer_addr = "127.0.0.1";
  CHECK(cidr(r, res).ok());
  r.peer_addr = "10.1.2.3";
  CHECK(cidr(r, res).ok());
  r.peer_addr = "192.168.1.1";
  CHECK(cidr(r, res).code == Code::kPermissionDenied);
  auto any = make_cidr_filter({});
  CHECK(any(r, res).ok());  // empty => allow all

  auto rl = make_rate_limit_filter(2);
  Response r1, r2, r3;
  CHECK(rl(r, r1).ok());
  CHECK(rl(r, r2).ok());
  CHECK(!rl(r, r3).ok());
  CHECK(r3.status_code() == 429);
  // invalid CIDR / peer -> no match (fail closed)
  auto bad = make_cidr_filter({"999.999.999.999/8", "notanip"});
  Request rb;
  Response resb;
  rb.peer_addr = "127.0.0.1";
  CHECK(bad(rb, resb).code == Code::kPermissionDenied);
  rb.peer_addr = "999.1.1.1";
  CHECK(make_cidr_filter({"10.0.0.0/8"})(rb, resb).code == Code::kPermissionDenied);
}

static void test_typed_json() {
  Request req;
  req.body = R"({"x":7,"s":"hi"})";
  auto d = req.json_as<DemoBody>();
  CHECK(d.x == 7);
  CHECK(d.s == "hi");
  CHECK(req.json()["x"] == 7);
  Response res;
  res.json(DemoBody{9, "ok"});  // struct -> JSON via nlohmann (no codegen)
  CHECK(res.body_str().find("\"x\":9") != std::string::npos);
}

static void test_disconnect() {
  Request req;
  CHECK(!req.client_disconnected());  // no detector
  bool closed = false;
  req.connection_closed_fn = [&] { return closed; };
  CHECK(!req.client_disconnected());
  closed = true;
  CHECK(req.client_disconnected());
}

static void test_overrides() {
  Router r;
  r.add_async("GET", "/a",
              [](const Request&, std::shared_ptr<Response>, Completion&) { return Status(); },
              2000);
  CHECK(r.override_timeout("GET", "/a", 50) == 0);    // tighten ok
  CHECK(r.override_timeout("GET", "/a", 5000) == 1);  // widening rejected
  CHECK(r.override_timeout("GET", "/x", 50) == -1);   // not found
  r.add("GET", "/s", [](const Request&, Response&) {});
  CHECK(r.override_timeout("GET", "/s", 50) == 0);    // sync: ignored
}

static void test_metrics() {
  Config cfg = Config::defaults();
  cfg.transports[0].port = test_port(10);
  cfg.admin_enabled = true;
  cfg.admin_port = test_port(11);
  Server srv(cfg);
  srv.get("/x", [](const Request&, Response& r) { r.text("ok"); });
  std::thread t([&] { srv.run(); });
  for (int i = 0; i < 300 && !srv.is_running(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  Client("127.0.0.1", test_port(10)).get("/x");  // generate request metrics
  Client admin("127.0.0.1", test_port(11));
  auto m = admin.get("/metrics", 5);  // retry while the admin transport warms up
  CHECK(m.status == 200);
  for (const char* name : {"axl_in_flight", "axl_executor_pending", "axl_executor_stalled",
                           "axl_timeouts_total", "axl_cancellations_total",
                           "axl_rate_limited_total", "axl_rejected_total"})
    CHECK(m.body.find(name) != std::string::npos);
  srv.stop();
  t.join();
}

int main() {
  test_status();
  test_router();
  test_codec();
  test_request();
  test_response();
  test_config();
  test_executor();
  test_completion();
  test_sse();
  test_ctx();
  test_drain();
  test_stall();
  test_admin();
  test_lifecycle();
  test_filter();
  test_typed_json();
  test_disconnect();
  test_overrides();
  test_metrics();
  std::printf("test_core: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
