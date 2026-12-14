// SPDX-License-Identifier: Apache-2.0
#include "axle/client.h"
#include <curl/curl.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

namespace axle {
namespace {

// curl_global_init is not thread-safe and must run once before any handle is
// created. A function-local static gives C++11 thread-safe one-time init; the
// destructor runs curl_global_cleanup at exit.
struct CurlGlobal {
  CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
  ~CurlGlobal() { curl_global_cleanup(); }
};
void ensure_curl() { static CurlGlobal g; }

// ---- write callbacks (named functions: curl_easy_setopt is variadic, so a
// ---- lambda would NOT decay to a function pointer through the varargs) ----

// Buffered: append to a std::string (unary get/post).
size_t write_to_string(char* p, size_t s, size_t n, void* ud) {
  static_cast<std::string*>(ud)->append(p, s * n);
  return s * n;
}

// Streaming: forward each chunk to a Receiver; return 0 to abort on false.
struct StreamCtx {
  CURL* h;
  const Receiver* recv;
  uint64_t received = 0;
  uint64_t total = 0;
  bool have_total = false;
};
size_t write_to_receiver(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<StreamCtx*>(ud);
  size_t bytes = s * n;
  if (!c->have_total) {  // Content-Length is known once headers have arrived
    curl_off_t clen = 0;
    curl_easy_getinfo(c->h, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &clen);
    c->total = clen > 0 ? static_cast<uint64_t>(clen) : 0;
    c->have_total = true;
  }
  if (!(*c->recv)(std::string_view(p, bytes), c->received, c->total)) return 0;  // abort
  c->received += bytes;
  return bytes;
}

// Download: write to a file, opened lazily so the mode can honor the status.
struct FileCtx {
  CURL* h;
  std::string dest;
  bool resume = false;
  FILE* fp = nullptr;
  uint64_t written = 0;
};
size_t write_to_file(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<FileCtx*>(ud);
  size_t bytes = s * n;
  if (!c->fp) {
    long code = 0;
    curl_easy_getinfo(c->h, CURLINFO_RESPONSE_CODE, &code);
    // Append only on a true partial (206). A 200 means the server ignored Range
    // and sent the whole file, so truncate to avoid a duplicated/corrupt head.
    const char* mode = (c->resume && code == 206) ? "ab" : "wb";
    c->fp = std::fopen(c->dest.c_str(), mode);
    if (!c->fp) return 0;  // cannot open destination -> abort
  }
  size_t w = std::fwrite(p, 1, bytes, c->fp);
  c->written += w;
  return w == bytes ? bytes : 0;  // short write (e.g. disk full) -> abort
}

// ---- SSE client state ----
struct SseCtx {
  std::atomic<bool>* running;
  void (*emit)(void*, const std::string&);  // bound to EventSource::Impl::emit_frame
  void* self;
  std::string buf;
};
size_t write_sse(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<SseCtx*>(ud);
  c->buf.append(p, s * n);
  size_t pos;
  while ((pos = c->buf.find("\n\n")) != std::string::npos) {
    c->emit(c->self, c->buf.substr(0, pos));
    c->buf.erase(0, pos + 2);
  }
  return c->running->load() ? s * n : 0;  // 0 aborts when stopped
}
// Progress callback: the only reliable way to cancel a blocking perform from
// another thread (also fires while the stream is idle waiting for data).
int xfer_cancel(void* ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  return static_cast<std::atomic<bool>*>(ud)->load() ? 0 : 1;  // 1 => abort
}

}  // namespace

// ---- Client ----
struct Client::Impl {
  std::string host;
  int port;
  std::string scheme = "http";
  std::string key, rid, ca;
  long timeout_ms = 5000;
  std::function<void(const Client::Metric&)> metrics;

  Impl(std::string h, int p) : host(std::move(h)), port(p) {}

  std::string url(const std::string& path) const {
    return scheme + "://" + host + ":" + std::to_string(port) + path;
  }
  curl_slist* base_headers(const std::string* content_type) const {
    curl_slist* h = nullptr;
    if (!key.empty()) h = curl_slist_append(h, ("Idempotency-Key: " + key).c_str());
    if (!rid.empty()) h = curl_slist_append(h, ("X-Request-ID: " + rid).c_str());
    if (content_type) h = curl_slist_append(h, ("Content-Type: " + *content_type).c_str());
    return h;
  }
  void apply_common(CURL* h, curl_slist* hdrs, const CallOpts& opts) const {
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);
    long t = opts.timeout_ms > 0 ? opts.timeout_ms : timeout_ms;
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, t);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, std::min<long>(t, 5000));
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);  // required for timeouts off the main thread
    if (scheme == "https") {
      curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
      curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
      if (!ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, ca.c_str());
    }
  }
  void report(const char* method, const std::string& path, const Client::Result& r) const {
    if (metrics) metrics(Client::Metric{method, path, r.status, r.elapsed_ms, r.bytes, r.status != 0});
  }

  // Shared unary path (GET/POST): buffered body + retry on transport failure / 5xx.
  Client::Result unary(const char* method, const std::string& path, const std::string* body,
                       const std::string* ct, int retries) {
    Client::Result last;
    for (int attempt = 0; attempt <= retries; ++attempt) {
      CURL* h = curl_easy_init();
      if (!h) { last.error = "curl_easy_init failed"; break; }
      std::string acc;
      curl_slist* hdrs = base_headers(ct);
      curl_easy_setopt(h, CURLOPT_URL, url(path).c_str());
      if (body) {
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body->c_str());
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, static_cast<long>(body->size()));
      } else {
        curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
      }
      curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_to_string);
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &acc);
      apply_common(h, hdrs, {});

      CURLcode rc = curl_easy_perform(h);
      long code = 0;
      curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
      curl_off_t us = 0;
      curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
      last.status = static_cast<int>(code);
      last.body = std::move(acc);
      last.elapsed_ms = static_cast<double>(us) / 1000.0;
      last.bytes = last.body.size();
      last.error = (rc == CURLE_OK || code != 0) ? std::string() : curl_easy_strerror(rc);
      curl_slist_free_all(hdrs);
      curl_easy_cleanup(h);

      if (rc == CURLE_OK && code < 500) break;  // definitive 2xx-4xx: stop retrying
      if (attempt < retries)
        std::this_thread::sleep_for(std::chrono::milliseconds(50 * (attempt + 1)));
    }
    report(method, path, last);
    return last;
  }
};

Client::Client(std::string host, int port) : impl_(new Impl(std::move(host), port)) {
  ensure_curl();
}
Client::~Client() = default;
void Client::set_idempotency_key(std::string key) { impl_->key = std::move(key); }
void Client::set_request_id(std::string rid) { impl_->rid = std::move(rid); }
void Client::set_tls(const std::string& ca_cert_path) {
  impl_->scheme = "https";
  impl_->ca = ca_cert_path;
}
void Client::set_timeout_ms(int ms) { impl_->timeout_ms = ms; }
void Client::set_metrics_callback(std::function<void(const Metric&)> fn) {
  impl_->metrics = std::move(fn);
}

Client::Result Client::get(const std::string& path, int retries) {
  return impl_->unary("GET", path, nullptr, nullptr, retries);
}
Client::Result Client::post(const std::string& path, const std::string& body,
                            const std::string& content_type, int retries) {
  return impl_->unary("POST", path, &body, &content_type, retries);
}

Client::Result Client::get_stream(const std::string& path, Receiver recv, const CallOpts& opts) {
  Result r;
  CURL* h = curl_easy_init();
  if (!h) { r.error = "curl_easy_init failed"; impl_->report("GET", path, r); return r; }
  StreamCtx sc{h, &recv, 0, 0, false};
  curl_slist* hdrs = impl_->base_headers(nullptr);
  curl_easy_setopt(h, CURLOPT_URL, impl_->url(path).c_str());
  curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_to_receiver);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &sc);
  impl_->apply_common(h, hdrs, opts);

  CURLcode rc = curl_easy_perform(h);
  long code = 0;
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
  curl_off_t us = 0;
  curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
  r.status = static_cast<int>(code);
  r.elapsed_ms = static_cast<double>(us) / 1000.0;
  r.bytes = sc.received;
  // CURLE_WRITE_ERROR just means the Receiver asked to stop — not a failure.
  if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR && code == 0) r.error = curl_easy_strerror(rc);
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(h);
  impl_->report("GET", path, r);
  return r;
}

Client::Result Client::download(const std::string& path, const std::string& dest_path,
                                const CallOpts& opts) {
  Result r;
  CURL* h = curl_easy_init();
  if (!h) { r.error = "curl_easy_init failed"; impl_->report("GET", path, r); return r; }
  curl_off_t offset = 0;
  if (opts.resume) {
    std::error_code ec;
    auto sz = std::filesystem::file_size(dest_path, ec);
    if (!ec) offset = static_cast<curl_off_t>(sz);
  }
  FileCtx fc{h, dest_path, opts.resume && offset > 0, nullptr, 0};
  curl_slist* hdrs = impl_->base_headers(nullptr);
  curl_easy_setopt(h, CURLOPT_URL, impl_->url(path).c_str());
  curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
  if (offset > 0) curl_easy_setopt(h, CURLOPT_RESUME_FROM_LARGE, offset);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_to_file);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &fc);
  impl_->apply_common(h, hdrs, opts);

  CURLcode rc = curl_easy_perform(h);
  long code = 0;
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
  curl_off_t us = 0;
  curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
  if (fc.fp) std::fclose(fc.fp);
  r.status = static_cast<int>(code);
  r.elapsed_ms = static_cast<double>(us) / 1000.0;
  r.bytes = fc.written;
  if (!fc.fp) r.error = "cannot open destination file";
  else if (rc != CURLE_OK && code == 0) r.error = curl_easy_strerror(rc);
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(h);
  impl_->report("GET", path, r);
  return r;
}

// ---- EventSource (SSE) ----
struct EventSource::Impl {
  std::string host, path;
  int port;
  std::string scheme = "http", ca, last_id;
  EventHandler handler;
  std::thread th;
  std::atomic<bool> running{false};

  Impl(std::string h, int p, std::string pt) : host(std::move(h)), path(std::move(pt)), port(p) {}

  std::string url() const {
    return scheme + "://" + host + ":" + std::to_string(port) + path;
  }
  static std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
  }
  // emit trampoline: SseCtx holds a void* + this thunk so the callback stays a
  // plain function pointer.
  static void emit_thunk(void* self, const std::string& frame) {
    static_cast<Impl*>(self)->emit_frame(frame);
  }
  void emit_frame(const std::string& frame) {
    std::string event = "message", data, id;
    std::istringstream ss(frame);
    std::string line;
    while (std::getline(ss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind("event:", 0) == 0) event = trim(line.substr(6));
      else if (line.rfind("data:", 0) == 0) {
        if (!data.empty()) data += "\n";
        data += trim(line.substr(5));
      } else if (line.rfind("id:", 0) == 0) id = trim(line.substr(3));
    }
    if (!id.empty()) last_id = id;
    if (handler && !data.empty()) handler(event, data, id);
  }
};

EventSource::EventSource(std::string host, int port, std::string path)
    : impl_(new Impl(std::move(host), port, std::move(path))) {
  ensure_curl();
}
EventSource::~EventSource() { stop(); }
void EventSource::on_event(EventHandler fn) { impl_->handler = std::move(fn); }
void EventSource::set_tls(const std::string& ca_cert_path) {
  impl_->scheme = "https";
  impl_->ca = ca_cert_path;
}

void EventSource::start() {
  impl_->running = true;
  impl_->th = std::thread([this] {
    int backoff = 100;
    while (impl_->running) {
      CURL* h = curl_easy_init();
      if (!h) break;
      SseCtx sc{&impl_->running, &Impl::emit_thunk, impl_.get(), ""};
      curl_slist* hdrs = nullptr;
      if (!impl_->last_id.empty())
        hdrs = curl_slist_append(hdrs, ("Last-Event-ID: " + impl_->last_id).c_str());
      curl_easy_setopt(h, CURLOPT_URL, impl_->url().c_str());
      curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
      curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);
      curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_sse);
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &sc);
      curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
      curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, &xfer_cancel);
      curl_easy_setopt(h, CURLOPT_XFERINFODATA, &impl_->running);
      curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
      curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
      // No CURLOPT_TIMEOUT_MS: an SSE stream is intentionally long-lived.
      if (impl_->scheme == "https") {
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
        if (!impl_->ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, impl_->ca.c_str());
      }
      curl_easy_perform(h);  // blocks until the stream ends or stop() aborts it
      curl_slist_free_all(hdrs);
      curl_easy_cleanup(h);
      if (!impl_->running) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(backoff));  // reconnect backoff
      backoff = std::min(backoff * 2, 5000);
    }
  });
}

void EventSource::stop() {
  impl_->running = false;
  if (impl_->th.joinable()) impl_->th.join();
}

}  // namespace axle
