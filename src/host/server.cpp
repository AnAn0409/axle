// SPDX-License-Identifier: Apache-2.0
// Axle Server impl — httplib engine + injected bounded TaskQueue.
// httplib types stay here (pimpl), never in public headers.
#include "axle/server.h"
#include "axle/request.h"
#include "axle/response.h"
#include "axle/codec.h"
#include "axle/executor.h"
#include "axle/log.h"
#include "engine/sse_state.h"
#include "httplib.h"
#include <fmt/format.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <mutex>
#include <utility>

namespace axle {

namespace {
// SSE frame format is the engine's job; content is the business's.
std::string format_frame(const SseFrame& f) {
  std::string out;
  if (!f.id.empty()) out += "id: " + f.id + "\n";
  if (!f.event.empty()) out += "event: " + f.event + "\n";
  if (f.retry_ms > 0) out += "retry: " + std::to_string(f.retry_ms) + "\n";
  std::string_view d = f.data;
  std::size_t start = 0;
  while (true) {
    auto nl = d.find('\n', start);
    auto line = (nl == std::string_view::npos) ? d.substr(start) : d.substr(start, nl - start);
    out += "data: ";
    out.append(line.data(), line.size());
    out += "\n";
    if (nl == std::string_view::npos) break;
    start = nl + 1;
  }
  out += "\n";
  return out;
}

// Runs on the connection worker; drains the per-stream queue to the socket.
bool sse_write(detail::SseState& st, httplib::DataSink& sink) {
  std::unique_lock<std::mutex> lk(st.m);
  st.cv.wait_for(lk, std::chrono::milliseconds(st.heartbeat_ms),
                 [&] { return !st.q.empty() || st.closed; });
  if (!st.q.empty()) {
    SseFrame f = std::move(st.q.front());
    st.q.pop_front();
    lk.unlock();
    if (!sink.is_writable()) { std::lock_guard<std::mutex> g(st.m); st.closed = true; return false; }
    auto frame = format_frame(f);
    sink.write(frame.data(), frame.size());
    return true;
  }
  if (st.closed) { lk.unlock(); return false; }
  lk.unlock();  // heartbeat
  if (!sink.is_writable()) { std::lock_guard<std::mutex> g(st.m); st.closed = true; return false; }
  sink.write(": hb\n\n", 5);
  return true;
}

// Multi-instance signal registry (lock-free; safe to read in a signal handler).
std::atomic<httplib::Server*> g_signal_servers[8] = {};
void axle_on_signal(int) {
  for (auto& p : g_signal_servers)
    if (auto* s = p.load()) s->stop();
}
int register_signal_server(httplib::Server* s) {
  for (int i = 0; i < 8; ++i) {
    httplib::Server* expected = nullptr;
    if (g_signal_servers[i].compare_exchange_strong(expected, s)) return i;
  }
  return -1;
}
void unregister_signal_server(int slot) {
  if (slot >= 0) g_signal_servers[slot].store(nullptr);
}
std::shared_ptr<ILogSink> make_log_sink(const Config& c) {
  if (c.log_sink == "null") return make_null_sink();
  if (c.log_sink == "file") return make_file_sink(c.log_path, c.log_rotate_mb, c.log_keep);
  return make_stdout_sink();
}

// Stamp a strong ETag (mtime + size) on a file response so a client can guard a
// resumed download with If-Range. When the validator the client presents no
// longer matches — the file changed underneath it — force a full 200 instead of
// a 206, so the client restarts cleanly rather than splicing new bytes onto a
// stale partial. The ETag is opaque (no HTTP-date needed); it only has to change
// when the file does.
void stamp_file_validators(const httplib::Request& hr, httplib::Response& hs,
                           const std::string& path) {
  std::error_code ec;
  auto ftime = std::filesystem::last_write_time(path, ec);
  if (ec) return;  // missing/unreadable: set_file_content will 404
  auto sz = std::filesystem::file_size(path, ec);
  if (ec) return;
  std::ostringstream os;
  // file_time_type::rep is __int128 on some stdlibs (Windows file clock), which
  // ostream cannot format; the ETag is opaque, so 64 bits of mtime is plenty.
  os << '"' << std::hex << static_cast<long long>(ftime.time_since_epoch().count())
     << '-' << static_cast<unsigned long long>(sz) << '"';
  const std::string etag = os.str();
  hs.set_header("ETag", etag);
  std::string ifr = hr.get_header_value("If-Range");  // header lookup is case-insensitive
  if (!ifr.empty() && ifr != etag) hs.status = 200;   // stale validator -> whole file
}
}  // namespace

struct Server::Impl {
  Config cfg;
  Logger logger_;
  Router router;
  CodecRegistry codecs;
  std::unique_ptr<httplib::Server> svr;  // plain Server or SSLServer (TLS)
  httplib::Server admin_svr;  // separate local transport, exempt from main admission
  std::map<std::string, Executor> executors_;
  std::mutex exec_mu_;
  std::atomic<std::uint64_t> requests_total{0};
  std::mutex metrics_mu_;
  std::map<int, std::uint64_t> by_status_;
  std::map<std::string, std::uint64_t> by_route_;
  std::atomic<int> in_flight{0};
  // Lock-free counters bumped on the request path (no metrics_mu_ on the hot path).
  std::atomic<std::uint64_t> timeouts_total{0};       // async deadline exceeded
  std::atomic<std::uint64_t> cancellations_total{0};  // client disconnect / canceled
  std::atomic<std::uint64_t> rate_limited_total{0};   // rate-limit filter rejects (429)
  std::atomic<std::uint64_t> rejected_total{0};       // any middleware admission reject
  std::atomic<int> state{0};  // 0 init, 1 running, 2 draining
  IPlatformAgent* agent = nullptr;
  std::vector<std::function<void()>> on_start_, on_drain_, on_unload_;
  std::vector<std::weak_ptr<detail::SseState>> streams_;
  std::mutex streams_mu_;
  std::vector<Middleware> middleware_;
  static constexpr int kNumBuckets = 12;
  static constexpr int kLatBucketsMs[kNumBuckets] = {1, 5, 10, 25, 50, 100,
                                                     250, 500, 1000, 2500, 5000, 10000};
  std::atomic<std::uint64_t> lat_bucket_[kNumBuckets + 1] = {};  // last = +Inf
  std::atomic<std::uint64_t> lat_sum_{0};
  std::atomic<std::uint64_t> lat_count_{0};
  void record_latency(std::int64_t ms) {
    lat_sum_.fetch_add(static_cast<std::uint64_t>(ms < 0 ? 0 : ms));
    lat_count_.fetch_add(1);
    int b = kNumBuckets;
    for (int i = 0; i < kNumBuckets; ++i)
      if (ms <= kLatBucketsMs[i]) { b = i; break; }
    lat_bucket_[b].fetch_add(1);
  }
  void record_metrics(const std::string& route, int status) {
    requests_total.fetch_add(1);
    std::lock_guard<std::mutex> lk(metrics_mu_);
    by_status_[status]++;
    // Cardinality cap: unmatched paths collapse to "unmatched"; bound label set.
    std::string key = route + "|" + std::to_string(status);
    if (by_route_.size() >= 256 && by_route_.find(key) == by_route_.end())
      key = "other|" + std::to_string(status);
    by_route_[key]++;
  }

  explicit Impl(Config c) : cfg(std::move(c)), logger_(make_log_sink(cfg)) {
    codecs.add(make_json_codec());
    codecs.set_default("json");
    LogLevel lv = LogLevel::Info;
    if (cfg.log_level == "debug") lv = LogLevel::Debug;
    else if (cfg.log_level == "warn") lv = LogLevel::Warn;
    else if (cfg.log_level == "error") lv = LogLevel::Error;
    logger_.set_level(lv);
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
    if (!cfg.tls.cert.empty()) {
      svr = std::make_unique<httplib::SSLServer>(
          cfg.tls.cert.c_str(), cfg.tls.key.c_str(),
          cfg.tls.client_ca.empty() ? nullptr : cfg.tls.client_ca.c_str());
    } else
#endif
    {
      svr = std::make_unique<httplib::Server>();
    }
    if (cfg.transports.size() > 1)
      logger_.log(LogLevel::Warn, "host", "",
                  "multiple transports configured; v1 uses only the first");
    if (!cfg.allow_cidr.empty()) middleware_.push_back(make_cidr_filter(cfg.allow_cidr));
    if (cfg.rate_limit_per_sec > 0)
      middleware_.push_back(make_rate_limit_filter(cfg.rate_limit_per_sec));
    // Admin endpoints on a SEPARATE local transport (admin_svr), exempt from
    // main-pool admission so diagnostics stay reachable under saturation.
    admin_svr.Get("/healthz", [this](const httplib::Request&, httplib::Response& res) {
      res.set_content(healthz_json().dump(), "application/json");
    });
    admin_svr.Get("/metrics", [this](const httplib::Request&, httplib::Response& res) {
      res.set_content(metrics_text(), "text/plain; version=0.0.4");
    });
    admin_svr.Get("/threadz", [this](const httplib::Request&, httplib::Response& res) {
      res.set_content(threadz_json().dump(), "application/json");
    });
    admin_svr.Get("/version", [](const httplib::Request&, httplib::Response& res) {
      res.set_content(R"({"name":"axle","version":"0.1.0-dev"})", "application/json");
    });
  }

  nlohmann::json healthz_json() {
    bool running = state.load() == 1;
    return nlohmann::json{{"status", running ? "ok" : "draining"},
                          {"state", running ? "running" : "draining"}};
  }
  nlohmann::json threadz_json() {
    nlohmann::json j;
    j["workers"] = cfg.transports.empty() ? 32 : cfg.transports.front().workers;
    nlohmann::json groups = nlohmann::json::array();
    {
      std::lock_guard<std::mutex> lk(exec_mu_);
      for (const auto& kv : executors_)
        groups.push_back({{"name", kv.first},
                          {"threads", kv.second.thread_count()},
                          {"pending", kv.second.pending()}});
    }
    j["groups"] = groups;
    return j;
  }
  std::string metrics_text() {
    std::string out = "# TYPE axl_requests_total counter\n";
    out += "axl_requests_total " + std::to_string(requests_total.load()) + "\n";
    out += "# TYPE axl_requests_by_status counter\n";
    {
      std::lock_guard<std::mutex> lk(metrics_mu_);
      for (const auto& kv : by_status_)
        out += "axl_requests_by_status{code=\"" + std::to_string(kv.first) + "\"} " +
               std::to_string(kv.second) + "\n";
      out += "# TYPE axl_requests_by_route counter\n";
      for (const auto& kv : by_route_) {
        auto sep = kv.first.rfind('|');
        out += "axl_requests_by_route{route=\"" + kv.first.substr(0, sep) + "\",code=\"" +
               kv.first.substr(sep + 1) + "\"} " + std::to_string(kv.second) + "\n";
      }
    }
    out += "# TYPE axl_sse_dropped_total counter\n";
    out += "axl_sse_dropped_total " + std::to_string(sse_dropped_total()) + "\n";
    out += "# TYPE axl_request_duration_ms histogram\n";
    std::uint64_t cum = 0;
    for (int i = 0; i < kNumBuckets; ++i) {
      cum += lat_bucket_[i].load();
      out += "axl_request_duration_ms_bucket{le=\"" + std::to_string(kLatBucketsMs[i]) +
             "\"} " + std::to_string(cum) + "\n";
    }
    cum += lat_bucket_[kNumBuckets].load();
    out += "axl_request_duration_ms_bucket{le=\"+Inf\"} " + std::to_string(cum) + "\n";
    out += "axl_request_duration_ms_sum " + std::to_string(lat_sum_.load()) + "\n";
    out += "axl_request_duration_ms_count " + std::to_string(lat_count_.load()) + "\n";
    // Gauges: live load. Executor groups are few, so the label set stays bounded.
    out += "# TYPE axl_in_flight gauge\n";
    out += "axl_in_flight " + std::to_string(in_flight.load()) + "\n";
    {
      std::lock_guard<std::mutex> lk(exec_mu_);
      out += "# TYPE axl_executor_pending gauge\n";
      for (const auto& kv : executors_)
        out += "axl_executor_pending{group=\"" + kv.first + "\"} " +
               std::to_string(kv.second.pending()) + "\n";
      out += "# TYPE axl_executor_stalled gauge\n";
      for (const auto& kv : executors_)
        out += "axl_executor_stalled{group=\"" + kv.first + "\"} " +
               (kv.second.stalled(cfg.stall_threshold_ms) ? "1" : "0") + "\n";
    }
    out += "# TYPE axl_timeouts_total counter\n";
    out += "axl_timeouts_total " + std::to_string(timeouts_total.load()) + "\n";
    out += "# TYPE axl_cancellations_total counter\n";
    out += "axl_cancellations_total " + std::to_string(cancellations_total.load()) + "\n";
    out += "# TYPE axl_rate_limited_total counter\n";
    out += "axl_rate_limited_total " + std::to_string(rate_limited_total.load()) + "\n";
    out += "# TYPE axl_rejected_total counter\n";
    out += "axl_rejected_total " + std::to_string(rejected_total.load()) + "\n";
    return out;
  }

  void handle(const httplib::Request& hr, httplib::Response& hs) {
    Request req;
    req.method = hr.method;
    req.path = hr.path;
    req.body = hr.body;
    req.content_type = hr.get_header_value("Content-Type");
    req.transport = cfg.transports.empty() ? "svc" : cfg.transports.front().id;
    req.peer_addr = hr.remote_addr;
    req.connection_closed_fn = hr.is_connection_closed;
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
    {
      auto pc = hr.peer_cert();
      req.peer_cert_subject = pc.subject_cn();  // client cert CN for auth middleware (mTLS)
    }
#endif
    auto incoming_rid = hr.get_header_value("X-Request-ID");
    if (!incoming_rid.empty()) req.ctx = Ctx(incoming_rid);  // trace propagation (inbound)
    for (const auto& kv : hr.headers) req.headers.emplace(kv.first, kv.second);
    auto qpos = hr.target.find('?');
    if (qpos != std::string::npos) req.raw_query = hr.target.substr(qpos + 1);
    req.last_event_id = hr.get_header_value("Last-Event-ID");

    struct Guard {
      Impl& impl;
      std::string rid;
      std::chrono::steady_clock::time_point t0;
      Guard(Impl& i, std::string r)
          : impl(i), rid(std::move(r)), t0(std::chrono::steady_clock::now()) {
        impl.in_flight.fetch_add(1);
      }
      ~Guard() {
        impl.in_flight.fetch_sub(1);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                     .count();
        impl.record_latency(ms);
        if (ms > impl.cfg.slow_request_ms) {
          impl.logger_.log(LogLevel::Warn, "slow", rid,
                           fmt::format("ms={} threshold_ms={}", ms, impl.cfg.slow_request_ms));
        }
      }
    } guard(*this, req.ctx.rid());

    auto m = router.match(hr.method, hr.path);
    if (m.route && m.route->mode == Mode::kStream) {
      req.params = m.params;
      auto stream = SseStream::make(64, 15000);  // queue cap / heartbeat ms: fixed defaults
      try { m.route->stream_handler(req, stream); } catch (...) { stream.close(); }
      auto st = stream.state();
      {
        std::lock_guard<std::mutex> lk(streams_mu_);
        streams_.erase(std::remove_if(streams_.begin(), streams_.end(),
                           [](const std::weak_ptr<detail::SseState>& w) { return w.expired(); }),
                       streams_.end());
        streams_.push_back(st);
      }
      hs.status = 200;
      hs.set_chunked_content_provider("text/event-stream",
          [st](size_t, httplib::DataSink& sink) { return sse_write(*st, sink); });
      record_metrics(req.method + " " + m.route->pattern, 200);
      if (cfg.access_log) {
        logger_.log(LogLevel::Info, "access", req.ctx.rid(),
                    fmt::format("GET {} -> 200 reason=stream cancel=-", req.path));
      }
      req.ctx.end();
      return;
    }
    if (m.route && m.route->mode == Mode::kAsync) {
      req.params = m.params;
      // res_ptr is written ONLY by the task. The engine reads it ONLY after the task
      // has Finished (happens-before via Completion's mutex). On timeout/disconnect the
      // engine finalizes from a SEPARATE Response and never touches res_ptr, so a late
      // task write is never read concurrently -> no data race (and shared_ptr keeps it
      // alive -> no UAF). Contract: the task writes Response BEFORE calling Finish.
      auto res_ptr = std::make_shared<Response>();
      res_ptr->set_request_id(req.ctx.rid());
      Completion done;
      Status st;
      try { st = m.route->async_handler(req, res_ptr, done); }
      catch (...) { st = Status(Code::kInternal); }

      auto finalize = [&](const Response& r) {
        record_metrics(req.method + " " + m.route->pattern, r.status_code());
        req.ctx.end();
        for (const auto& kv : r.headers()) hs.set_header(kv.first, kv.second);
        if (r.is_file()) {
          // Data-plane download via async result: engine picks 200/206/404/416.
          stamp_file_validators(hr, hs, r.file_path());  // ETag + If-Range guard
          hs.set_file_content(r.file_path(), r.content_type());
        } else {
          hs.status = r.status_code() == 0 ? 499 : r.status_code();
          hs.set_content(r.body_str(), r.content_type());
        }
      };

      if (!st.ok()) {
        // Synchronous reject: handler posted no pending task; engine owns res_ptr.
        res_ptr->error(st);
        finalize(*res_ptr);
        return;
      }
      // Wait for Finish, polling client disconnect + deadline.
      auto deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(m.route->deadline_ms);
      bool disconnected = false;
      while (!done.finished()) {
        if (req.client_disconnected()) { disconnected = true; break; }
        if (std::chrono::steady_clock::now() >= deadline) break;  // deadline exceeded
        done.wait_for(10);
      }
      if (done.finished()) {
        finalize(*res_ptr);  // HB via Completion -> safe read of task-written Response
      } else if (disconnected) {
        req.ctx.cancel();    // disconnect -> cancel chain
        cancellations_total.fetch_add(1);
        Response r; r.set_request_id(req.ctx.rid()); r.error(Status(Code::kCanceled));
        finalize(r);
      } else {               // timed_out: late task Finish/write discarded, never read
        timeouts_total.fetch_add(1);
        Response r; r.set_request_id(req.ctx.rid()); r.error(Status(Code::kDeadlineExceeded));
        finalize(r);
      }
      return;
    }
    Response res;
    res.set_request_id(req.ctx.rid());
    const char* reason = "ok";
    if (!m.route) {
      if (m.path_hit) {
        reason = "method_not_allowed";
        res.status(405).header("Allow", m.allow)
           .body(R"({"code":405,"message":"method not allowed"})", "application/json");
      } else {
        reason = "not_found";
        res.error(Status(Code::kNotFound));
      }
    } else {
      req.params = m.params;
      bool short_circuit = false;
      for (auto& mw : middleware_) {
        Status fst = mw(req, res);
        if (!fst.ok()) {
          if (res.status_code() == 200) res.error(fst);
          reason = "filtered";
          short_circuit = true;
          rejected_total.fetch_add(1);
          if (fst.code == Code::kResourceExhausted) rate_limited_total.fetch_add(1);
          break;
        }
      }
      if (!short_circuit && !req.content_type.empty()) {
        auto ct = req.content_type.substr(0, req.content_type.find(';'));
        ICodec* codec = codecs.find(ct);
        if (!codec) {
          reason = "unsupported_media_type";
          res.error(Status(Code::kUnsupportedMediaType));
          short_circuit = true;
        } else {
          auto st = codec->validate(req.body);
          if (!st.ok()) { reason = "invalid_argument"; res.error(st); short_circuit = true; }
        }
      }
      if (!short_circuit) {
        try {
          m.route->handler(req, res);
        } catch (...) {
          reason = "internal";
          res.error(Status(Code::kInternal));  // exceptions never cross framework boundary
        }
      }
    }

    record_metrics(m.route ? req.method + " " + m.route->pattern : "unmatched",
                   res.status_code());
    const char* cancel_source =
        res.status_code() == 0 ? "canceled" : (state.load() == 2 ? "drain" : "-");
    if (cfg.access_log) {
      logger_.log(LogLevel::Info, "access", req.ctx.rid(),
                  fmt::format("{} {} -> {} reason={} cancel={}", req.method, req.path,
                              res.status_code(), reason, cancel_source));
    }
    req.ctx.end();  // terminate generation after response
    if (res.status_code() == 0) {  // kCanceled: no body
      cancellations_total.fetch_add(1);
      hs.status = 499;
      return;
    }
    for (const auto& kv : res.headers()) hs.set_header(kv.first, kv.second);
    if (res.is_file()) {
      // Data-plane download: leave status unset so the engine picks 200 (full)
      // / 206 (Range) / 404 (missing) / 416 (bad range) and streams the mmap'd
      // file in chunks. set_file_content clears any body + Content-Type header.
      stamp_file_validators(hr, hs, res.file_path());  // ETag + If-Range guard
      hs.set_file_content(res.file_path(), res.content_type());
    } else {
      hs.status = res.status_code();
      hs.set_content(res.body_str(), res.content_type());
    }
  }
};

Server::Server(Config cfg) : impl_(new Impl(std::move(cfg))) {}
Server::~Server() = default;

Server& Server::route(std::string_view method, std::string_view path, Handler h) {
  impl_->router.add(method, path, std::move(h));
  return *this;
}
Server& Server::use(Middleware mw) {
  impl_->middleware_.push_back(std::move(mw));
  return *this;
}
Executor Server::executor(std::string_view name) {
  std::lock_guard<std::mutex> lk(impl_->exec_mu_);
  auto it = impl_->executors_.find(std::string(name));
  if (it != impl_->executors_.end()) return it->second;
  auto ex = Executor::make(std::string(name), 4, 256);  // threads / queue cap: fixed defaults
  impl_->executors_.emplace(std::string(name), ex);
  return ex;
}

Server& Server::sse(std::string_view path, StreamHandler h) {
  impl_->router.add_stream(path, std::move(h));
  return *this;
}

Server& Server::async_route(std::string_view method, std::string_view path, AsyncHandler h,
                            int deadline_ms) {
  impl_->router.add_async(method, path, std::move(h), deadline_ms);
  return *this;
}

Server& Server::platform(IPlatformAgent* agent) {
  impl_->agent = agent;
  return *this;
}
Server& Server::on_start(std::function<void()> fn) {
  impl_->on_start_.push_back(std::move(fn));
  return *this;
}
Server& Server::on_drain(std::function<void()> fn) {
  impl_->on_drain_.push_back(std::move(fn));
  return *this;
}
Server& Server::on_unload(std::function<void()> fn) {
  impl_->on_unload_.push_back(std::move(fn));
  return *this;
}

Server& Server::get(std::string_view p, Handler h) { return route("GET", p, std::move(h)); }
Server& Server::post(std::string_view p, Handler h) { return route("POST", p, std::move(h)); }
Server& Server::put(std::string_view p, Handler h) { return route("PUT", p, std::move(h)); }
Server& Server::del(std::string_view p, Handler h) { return route("DELETE", p, std::move(h)); }
Server& Server::patch(std::string_view p, Handler h) { return route("PATCH", p, std::move(h)); }

void Server::run() {
  // Tighten-only route overrides; widening rejected at startup.
  for (const auto& ov : impl_->cfg.route_overrides) {
    auto sp = ov.match.find(' ');
    if (sp == std::string::npos) continue;
    if (ov.timeout_ms > 0) {
      int r = impl_->router.override_timeout(ov.match.substr(0, sp), ov.match.substr(sp + 1),
                                             ov.timeout_ms);
      if (r == 1) throw std::runtime_error("route_overrides widen timeout: " + ov.match);
    }
  }
  const auto& t = impl_->cfg.transports.front();
  // Inject bounded queue: replaces httplib's default pool.
  // Bounded: base=max=workers (no dynamic thread growth), queue capped at backlog.
  // httplib v0.70 ThreadPool(n, max_n, mqr): mqr=0 would be UNBOUNDED — must pass backlog.
  impl_->svr->new_task_queue = [&t]() -> httplib::TaskQueue* {
    return new httplib::ThreadPool(t.workers, t.workers, t.backlog);
  };
  impl_->svr->set_keep_alive_timeout(t.keep_alive_timeout_s);
  impl_->svr->set_keep_alive_max_count(100);
  impl_->svr->set_payload_max_length(t.max_body_bytes);
  impl_->svr->set_read_timeout(t.read_timeout_ms / 1000, (t.read_timeout_ms % 1000) * 1000);
  impl_->svr->set_write_timeout(t.write_timeout_ms / 1000, (t.write_timeout_ms % 1000) * 1000);
  // Catch-all per-method handlers: httplib reads the body BEFORE invoking these
  // (pre_routing_handler runs before body read, so it cannot be used here).
  auto catch_all = [this](const httplib::Request& req, httplib::Response& res) {
    impl_->handle(req, res);
  };
  impl_->svr->Get(R"(.*)", catch_all);
  impl_->svr->Post(R"(.*)", catch_all);
  impl_->svr->Put(R"(.*)", catch_all);
  impl_->svr->Delete(R"(.*)", catch_all);
  impl_->svr->Patch(R"(.*)", catch_all);
  std::thread admin_thread;
  if (impl_->cfg.admin_enabled) {
    impl_->admin_svr.new_task_queue = [this]() -> httplib::TaskQueue* {
      return new httplib::ThreadPool(impl_->cfg.admin_workers, impl_->cfg.admin_workers, 16);
    };
    impl_->admin_svr.set_keep_alive_timeout(5);
    admin_thread = std::thread([this] {
      impl_->admin_svr.listen(impl_->cfg.admin_bind, impl_->cfg.admin_port);
    });
  }
  for (auto& fn : impl_->on_start_) {
    try { fn(); } catch (...) { impl_->logger_.log(LogLevel::Error, "lifecycle", "", "on_start hook threw"); }
  }
  impl_->state.store(1);
  int sig_slot = register_signal_server(impl_->svr.get());
  std::signal(SIGTERM, axle_on_signal);
  std::signal(SIGINT, axle_on_signal);
  std::thread watchdog;
  if (impl_->agent) {
    impl_->agent->notify_ready();
    auto interval = impl_->agent->watchdog_interval();
    if (interval.count() > 0) {
      watchdog = std::thread([this, interval] {
        while (impl_->state.load() == 1) {
          HealthSnapshot h;
          h.healthy = true;
          h.in_flight = static_cast<std::uint64_t>(impl_->in_flight.load());
          {
            std::lock_guard<std::mutex> lk(impl_->exec_mu_);
            for (const auto& kv : impl_->executors_) {
              if (kv.second.stalled(impl_->cfg.stall_threshold_ms)) {
                h.healthy = false;  // stop feeding => supervisor restarts
                h.stalled_groups++;
              }
            }
          }
          impl_->agent->report_health(h);
          std::this_thread::sleep_for(interval);
        }
      });
    }
  }
  // Check listen() result; retry with backoff on bind failure (port in use /
  // network not ready at boot). Never silently "fake start".
  bool listening = false;
  for (int attempt = 0; attempt < 5 && !listening; ++attempt) {
    if (t.type == "unix") {
      impl_->svr->set_address_family(AF_UNIX);
      listening = impl_->svr->listen(t.path, 80);  // non-zero port required for AF_UNIX
    } else {
      listening = impl_->svr->listen(t.bind, t.port);
    }
    if (!listening) {
      impl_->logger_.log(LogLevel::Warn, "host", "",
                         fmt::format("listen failed (attempt {}/5), retrying", attempt + 1));
      std::this_thread::sleep_for(std::chrono::milliseconds(500 * (attempt + 1)));
    }
  }
  if (!listening) {
    impl_->admin_svr.stop();
    if (admin_thread.joinable()) admin_thread.join();
    impl_->state.store(2);
    if (watchdog.joinable()) watchdog.join();
    unregister_signal_server(sig_slot);
    impl_->logger_.log(LogLevel::Error, "host", "", "listen failed after retries; aborting");
    throw std::runtime_error("axle: listen failed (port in use / network not ready)");
  }
  // === Six-step drain ===
  // 1. healthz red + watchdog stops feeding (state -> draining; watchdog loop exits).
  impl_->state.store(2);
  // 2. stop accepting already happened via svr.stop() (signal handler).
  // 3. on_drain hooks: SSE send still legal here -> services push final events.
  for (auto& fn : impl_->on_drain_) {
    try { fn(); } catch (...) { impl_->logger_.log(LogLevel::Error, "lifecycle", "", "on_drain hook threw"); }
  }
  // 4. close all live SSE streams -> write loops exit -> internal on_closed.
  {
    std::lock_guard<std::mutex> lk(impl_->streams_mu_);
    for (auto& w : impl_->streams_) {
      if (auto st = w.lock()) {
        std::lock_guard<std::mutex> slk(st->m);
        st->closed = true;
        st->generation++;
        st->cv.notify_all();
      }
    }
  }
  // Signal background executors to stop (cooperative; long tasks poll stopped()).
  {
    std::lock_guard<std::mutex> lk(impl_->exec_mu_);
    for (auto& kv : impl_->executors_) kv.second.stop();
  }
  // 5. wait in-flight requests up to drain_timeout (timed-out -> client sees close/504).
  auto deadline = std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(impl_->cfg.drain_timeout_ms);
  while (impl_->in_flight.load() > 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  // 6. on_unload hooks (cleanup) -> stop admin/timers -> exit.
  for (auto& fn : impl_->on_unload_) {
    try { fn(); } catch (...) { impl_->logger_.log(LogLevel::Error, "lifecycle", "", "on_unload hook threw"); }
  }
  impl_->admin_svr.stop();
  if (admin_thread.joinable()) admin_thread.join();
  if (impl_->agent) impl_->agent->notify_stopping();
  if (watchdog.joinable()) watchdog.join();
  unregister_signal_server(sig_slot);
}

void Server::stop() { impl_->svr->stop(); }
bool Server::is_running() const { return impl_->svr->is_running(); }

}  // namespace axle
