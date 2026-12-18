// SPDX-License-Identifier: Apache-2.0
#include "axle/client.h"
#include <curl/curl.h>
#include <algorithm>
#include <atomic>
#include <cctype>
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

// One reusable easy handle per thread. curl keeps live connections, the DNS cache
// and the session-ID cache on a handle, so reusing it lets repeated calls to the
// same host skip the TCP/TLS handshake. curl_easy_reset before each call clears
// the per-request options but keeps those caches. The handle is freed when its
// thread exits. (A cross-thread pool is a separate design; this is per-thread.)
struct ThreadEasy {
  CURL* h = nullptr;
  ~ThreadEasy() { if (h) curl_easy_cleanup(h); }
};
thread_local ThreadEasy g_thread_easy;
CURL* acquire_handle() {
  if (!g_thread_easy.h) g_thread_easy.h = curl_easy_init();
  if (g_thread_easy.h) curl_easy_reset(g_thread_easy.h);
  return g_thread_easy.h;
}

// ---- write callbacks (named functions: curl_easy_setopt is variadic, so a
// ---- lambda would NOT decay to a function pointer through the varargs) ----

// Buffered: append to a std::string (unary get/post), aborting past the cap.
struct BodyCtx {
  std::string* out;
  uint64_t max_bytes = 0;  // 0 = unlimited
  uint64_t received = 0;
  bool exceeded = false;
};
size_t write_to_string(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<BodyCtx*>(ud);
  size_t bytes = s * n;
  if (c->max_bytes && c->received + bytes > c->max_bytes) { c->exceeded = true; return 0; }
  c->out->append(p, bytes);
  c->received += bytes;
  return bytes;
}

std::string trim_ascii(const std::string& s) {
  size_t b = s.find_first_not_of(" \t");
  if (b == std::string::npos) return "";
  return s.substr(b, s.find_last_not_of(" \t") - b + 1);
}
bool ieq_ascii(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i]; ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  return i == a.size() && !b[i];
}

// Header callback: collect response headers into a case-insensitive map. A new
// status line clears the map, so after redirects / 100-continue it ends up
// holding the FINAL response's headers. It also parses Content-Range, which lets
// a resumed download verify the server honored the requested byte offset and
// learn the full entity size (a 206's Content-Length is only the partial size).
struct HeaderCtx {
  Headers* out;
  bool resume = false;
  long long want_offset = 0;
  bool range_mismatch = false;  // 206 did not start at want_offset
  long long full_size = -1;     // entity total from Content-Range, -1 if unknown
};
size_t header_collect(char* buffer, size_t size, size_t nitems, void* ud) {
  size_t n = size * nitems;
  auto* ctx = static_cast<HeaderCtx*>(ud);
  std::string line(buffer, n);
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
  if (line.compare(0, 5, "HTTP/") == 0) {  // status line begins a fresh block
    ctx->out->clear();
    ctx->range_mismatch = false;
    return n;
  }
  auto colon = line.find(':');
  if (colon == std::string::npos) return n;  // blank or malformed: ignore
  std::string key = trim_ascii(line.substr(0, colon));
  std::string val = trim_ascii(line.substr(colon + 1));
  (*ctx->out)[key] = val;
  if (ieq_ascii(key, "content-range")) {
    long long start = -1, end = -1, total = -1;
    int got = std::sscanf(val.c_str(), "bytes %lld-%lld/%lld", &start, &end, &total);
    if (got >= 1 && ctx->resume && start >= 0 && start != ctx->want_offset)
      ctx->range_mismatch = true;  // server shifted/ignored our offset
    if (got >= 3 && total >= 0) ctx->full_size = total;
  }
  return n;
}

// Streaming: forward each chunk to a Receiver; return 0 to abort on false.
struct StreamCtx {
  CURL* h;
  const Receiver* recv;
  HeaderCtx* hc;
  uint64_t max_bytes = 0;  // 0 = unlimited
  uint64_t received = 0;
  uint64_t total = 0;
  bool have_total = false;
  bool exceeded = false;
};
size_t write_to_receiver(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<StreamCtx*>(ud);
  size_t bytes = s * n;
  if (c->max_bytes && c->received + bytes > c->max_bytes) { c->exceeded = true; return 0; }
  if (!c->have_total) {  // headers have arrived by the first body byte
    if (c->hc->full_size >= 0) c->total = static_cast<uint64_t>(c->hc->full_size);
    else {
      curl_off_t clen = 0;
      curl_easy_getinfo(c->h, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &clen);
      c->total = clen > 0 ? static_cast<uint64_t>(clen) : 0;
    }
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
  HeaderCtx* hc = nullptr;
  uint64_t max_bytes = 0;  // 0 = unlimited
  FILE* fp = nullptr;
  uint64_t written = 0;
  bool exceeded = false;
};
size_t write_to_file(char* p, size_t s, size_t n, void* ud) {
  auto* c = static_cast<FileCtx*>(ud);
  if (c->hc->range_mismatch) return 0;  // bad 206 offset: refuse, caller retries full
  size_t bytes = s * n;
  if (c->max_bytes && c->written + bytes > c->max_bytes) { c->exceeded = true; return 0; }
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
  std::vector<std::string> default_headers;
  long timeout_ms = 5000;
  uint64_t max_response_bytes = 64ull * 1024 * 1024;  // 64 MiB safety net; 0 = unlimited
  std::function<void(const Client::Metric&)> metrics;

  Impl(std::string h, int p) : host(std::move(h)), port(p) {}

  std::string url(const std::string& path) const {
    return scheme + "://" + host + ":" + std::to_string(port) + path;
  }
  curl_slist* base_headers(const std::string* content_type,
                           const std::vector<std::string>* extra = nullptr) const {
    curl_slist* h = nullptr;
    for (const auto& hdr : default_headers) h = curl_slist_append(h, hdr.c_str());
    if (!key.empty()) h = curl_slist_append(h, ("Idempotency-Key: " + key).c_str());
    if (!rid.empty()) h = curl_slist_append(h, ("X-Request-ID: " + rid).c_str());
    if (content_type) h = curl_slist_append(h, ("Content-Type: " + *content_type).c_str());
    if (extra)
      for (const auto& hdr : *extra) h = curl_slist_append(h, hdr.c_str());
    return h;
  }
  // Options shared by every transfer. Timeouts are applied separately: the
  // control plane wants one bounded deadline, the data plane must not be cut
  // off mid-transfer (see apply_bounded_timeout / apply_stream_timeout).
  void apply_common(CURL* h, curl_slist* hdrs, const CallOpts& opts) const {
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);  // required for timeouts off the main thread
    if (opts.follow) {
      curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
      curl_easy_setopt(h, CURLOPT_MAXREDIRS, static_cast<long>(opts.max_redirects));
      // Pin redirects to HTTP(S); never let a 3xx pivot to file://, gopher://, etc.
      // The string form needs curl >= 7.85; the bitmask covers the older floor
      // (it is deprecated there-but-warned only on newer curl, hence the guard).
#if CURL_AT_LEAST_VERSION(7, 85, 0)
      curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "HTTP,HTTPS");
#else
      curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
      // CURLOPT_UNRESTRICTED_AUTH stays off, so curl drops Authorization/Cookie
      // when a redirect crosses to a different host.
    }
    if (scheme == "https") {
      curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
      curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
      if (!ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, ca.c_str());
    }
  }
  // Control plane (unary): one total deadline for the whole call.
  void apply_bounded_timeout(CURL* h, const CallOpts& opts) const {
    long t = opts.timeout_ms > 0 ? opts.timeout_ms : timeout_ms;
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, t);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, std::min<long>(t, 5000));
  }
  // Data plane (stream/download): a total deadline alone would kill a large but
  // healthy transfer, so bound the connect, abort on a stall (< 1 KiB/s for 30 s),
  // and keep a generous overall backstop. CallOpts.timeout_ms overrides the cap.
  void apply_stream_timeout(CURL* h, const CallOpts& opts) const {
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1024L);  // bytes/sec
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 30L);     // ...sustained this long
    long cap = opts.timeout_ms > 0 ? opts.timeout_ms : 30 * 60 * 1000L;
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, cap);
  }
  uint64_t effective_max(const CallOpts& opts) const {
    return opts.max_bytes > 0 ? opts.max_bytes : max_response_bytes;
  }
  void report(const char* method, const std::string& path, const Client::Result& r) const {
    if (metrics) metrics(Client::Metric{method, path, r.status, r.elapsed_ms, r.bytes, r.status != 0});
  }

  // Shared unary path (GET/POST): buffered body + retry on transport failure / 5xx.
  Client::Result unary(const char* method, const std::string& path, const std::string* body,
                       const std::string* ct, int retries) {
    Client::Result last;
    for (int attempt = 0; attempt <= retries; ++attempt) {
      CURL* h = acquire_handle();
      if (!h) { last.error = "curl handle unavailable"; break; }
      std::string acc;
      BodyCtx bc{&acc, max_response_bytes, 0, false};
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
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &bc);
      curl_easy_setopt(h, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(max_response_bytes));
      HeaderCtx hc{&last.headers, false, 0, false, -1};
      curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &header_collect);
      curl_easy_setopt(h, CURLOPT_HEADERDATA, &hc);
      apply_common(h, hdrs, {});
      apply_bounded_timeout(h, {});

      CURLcode rc = curl_easy_perform(h);
      long code = 0;
      curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
      curl_off_t us = 0;
      curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
      last.elapsed_ms = static_cast<double>(us) / 1000.0;
      curl_slist_free_all(hdrs);

      if (bc.exceeded || rc == CURLE_FILESIZE_EXCEEDED) {  // body over cap: not retryable
        last.status = 0;
        last.body.clear();
        last.bytes = 0;
        last.error = "response body exceeds " + std::to_string(max_response_bytes) + "-byte cap";
        break;
      }
      last.status = static_cast<int>(code);
      last.body = std::move(acc);
      last.bytes = last.body.size();
      last.error = (rc == CURLE_OK || code != 0) ? std::string() : curl_easy_strerror(rc);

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
void Client::set_default_headers(std::vector<std::string> headers) {
  impl_->default_headers = std::move(headers);
}
void Client::set_tls(const std::string& ca_cert_path) {
  impl_->scheme = "https";
  impl_->ca = ca_cert_path;
}
void Client::set_timeout_ms(int ms) { impl_->timeout_ms = ms; }
void Client::set_max_response_bytes(uint64_t bytes) { impl_->max_response_bytes = bytes; }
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
  CURL* h = acquire_handle();
  if (!h) { r.error = "curl handle unavailable"; impl_->report("GET", path, r); return r; }
  const uint64_t cap = impl_->effective_max(opts);
  HeaderCtx hc{&r.headers, false, 0, false, -1};
  StreamCtx sc{h, &recv, &hc, cap, 0, 0, false, false};
  curl_slist* hdrs = impl_->base_headers(nullptr, &opts.headers);
  curl_easy_setopt(h, CURLOPT_URL, impl_->url(path).c_str());
  curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_to_receiver);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &sc);
  curl_easy_setopt(h, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(cap));
  curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &header_collect);
  curl_easy_setopt(h, CURLOPT_HEADERDATA, &hc);
  impl_->apply_common(h, hdrs, opts);
  impl_->apply_stream_timeout(h, opts);

  CURLcode rc = curl_easy_perform(h);
  long code = 0;
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
  curl_off_t us = 0;
  curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
  r.status = static_cast<int>(code);
  r.elapsed_ms = static_cast<double>(us) / 1000.0;
  r.bytes = sc.received;
  if (sc.exceeded || rc == CURLE_FILESIZE_EXCEEDED) {
    r.status = 0;
    r.error = "response body exceeds " + std::to_string(cap) + "-byte cap";
  } else if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR && code == 0) {
    // CURLE_WRITE_ERROR alone just means the Receiver asked to stop — not a failure.
    r.error = curl_easy_strerror(rc);
  }
  curl_slist_free_all(hdrs);
  impl_->report("GET", path, r);
  return r;
}

Client::Result Client::download(const std::string& path, const std::string& dest_path,
                                const CallOpts& opts) {
  Result r;
  bool allow_resume = opts.resume;
  const uint64_t cap = impl_->effective_max(opts);
  // At most two passes: the resume attempt, then — only if the server answered
  // with a 206 whose Content-Range start does not match our offset — a clean
  // full re-download (a mis-aligned splice would silently corrupt the file).
  for (int attempt = 0; attempt < 2; ++attempt) {
    CURL* h = acquire_handle();
    if (!h) { r.error = "curl handle unavailable"; break; }
    curl_off_t offset = 0;
    if (allow_resume) {
      std::error_code ec;
      auto sz = std::filesystem::file_size(dest_path, ec);
      if (!ec) offset = static_cast<curl_off_t>(sz);
    }
    bool resuming = allow_resume && offset > 0;
    r = Result();
    HeaderCtx hc{&r.headers, resuming, static_cast<long long>(offset), false, -1};
    FileCtx fc{h, dest_path, resuming, &hc, cap, nullptr, 0, false};
    curl_slist* hdrs = impl_->base_headers(nullptr, &opts.headers);
    if (resuming) {
      // Send Range as a plain header, not CURLOPT_RESUME_FROM: curl answers a
      // 200 to RESUME_FROM with CURLE_RANGE_ERROR, but a stale If-Range
      // deliberately yields a 200 full body we want to accept and restart from
      // (write_to_file truncates on a 200, appends on a 206).
      hdrs = curl_slist_append(hdrs, ("Range: bytes=" + std::to_string(offset) + "-").c_str());
      if (!opts.if_range.empty())
        hdrs = curl_slist_append(hdrs, ("If-Range: " + opts.if_range).c_str());
    }
    curl_easy_setopt(h, CURLOPT_URL, impl_->url(path).c_str());
    curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &write_to_file);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &fc);
    curl_easy_setopt(h, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(cap));
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &header_collect);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &hc);
    impl_->apply_common(h, hdrs, opts);
    impl_->apply_stream_timeout(h, opts);

    CURLcode rc = curl_easy_perform(h);
    long code = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    curl_off_t us = 0;
    curl_easy_getinfo(h, CURLINFO_TOTAL_TIME_T, &us);
    if (fc.fp) std::fclose(fc.fp);
    curl_slist_free_all(hdrs);

    if (hc.range_mismatch || (resuming && code == 416)) {
      // The partial no longer lines up with the file: a 206 that started at the
      // wrong offset, or a 416 because the file shrank. Discard it and re-fetch
      // the whole file rather than risk a corrupt splice.
      std::error_code ec;
      std::filesystem::remove(dest_path, ec);
      allow_resume = false;  // next pass fetches the whole file
      continue;
    }
    r.status = static_cast<int>(code);
    r.elapsed_ms = static_cast<double>(us) / 1000.0;
    r.bytes = fc.written;
    if (fc.exceeded || rc == CURLE_FILESIZE_EXCEEDED) {
      r.status = 0;
      r.error = "response body exceeds " + std::to_string(cap) + "-byte cap";
    } else if (!fc.fp && code != 0) {
      r.error = "cannot open destination file";
    } else if (rc != CURLE_OK && code == 0) {
      r.error = curl_easy_strerror(rc);
    }
    break;
  }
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
