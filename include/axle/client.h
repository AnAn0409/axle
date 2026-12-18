// SPDX-License-Identifier: Apache-2.0
// Axle outbound client (libcurl transport). Unary with retry + idempotency-key
// passthrough + timeout; streaming and resumable download for the data plane;
// EventSource (SSE) with auto-reconnect + Last-Event-ID. pimpl hides libcurl so
// no curl type leaks into the public header. No discovery/LB (static topology).
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace axle {

// HTTP field names are case-insensitive (RFC 9110), so response headers live in
// a case-insensitive map: r.headers["content-range"] finds "Content-Range".
struct HeaderLess {
  bool operator()(const std::string& a, const std::string& b) const {
    return std::lexicographical_compare(
        a.begin(), a.end(), b.begin(), b.end(),
        [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
  }
};
using Headers = std::map<std::string, std::string, HeaderLess>;

// Streaming sink: invoked with each chunk as it arrives (constant memory, the
// body is never fully buffered). Return false to abort the transfer. `received`
// is bytes so far; `total` is the expected size, or 0 when the server sent no
// Content-Length (chunked).
using Receiver =
    std::function<bool(std::string_view chunk, uint64_t received, uint64_t total)>;

// Per-call overrides; empty/zero fields fall back to the Client defaults.
struct CallOpts {
  int timeout_ms = 0;                // 0 => client default
  std::vector<std::string> headers;  // extra request headers, each "Name: Value"
  bool resume = false;               // download(): continue a partial file via Range/206
  // download() with resume: send If-Range holding a validator (ETag) the caller
  // saved from an earlier Result.headers. If the file changed since, the server
  // replies 200 (whole file) instead of a 206 that would splice onto stale bytes.
  std::string if_range;
  bool follow = false;     // follow 3xx redirects (Authorization drops cross-host)
  int max_redirects = 5;   // hop cap when follow is set
  uint64_t max_bytes = 0;  // response body cap; 0 => the client default
};

class Client {
 public:
  struct Result {
    int status = 0;         // HTTP status; 0 = transport failure (no response)
    std::string body;       // response body (left empty when streamed to a sink)
    double elapsed_ms = 0;  // total request latency (connect + transfer)
    uint64_t bytes = 0;     // body bytes received
    std::string error;      // transport error text when status == 0
    Headers headers;        // response headers (case-insensitive); empty if no response
    bool ok() const { return status >= 200 && status < 300; }
  };

  // One latency/size sample, pushed per call when a metrics callback is set.
  struct Metric {
    std::string method;
    std::string path;
    int status = 0;
    double elapsed_ms = 0;
    uint64_t bytes = 0;
    bool ok = false;  // got an HTTP response (transport succeeded)
  };

  Client(std::string host, int port);
  ~Client();
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  void set_idempotency_key(std::string key);     // sent as Idempotency-Key header
  void set_request_id(std::string rid);          // sent as X-Request-ID (trace propagation)
  void set_default_headers(std::vector<std::string> headers);  // every call, e.g. "Authorization: Bearer x"
  void set_tls(const std::string& ca_cert_path); // https + server cert verification
  void set_timeout_ms(int ms);
  void set_max_response_bytes(uint64_t bytes);  // cap any response body; 0 = unlimited
  void set_metrics_callback(std::function<void(const Metric&)> fn);  // per-call latency

  // Unary (buffered body). Retries on transport failure / 5xx; 4xx is not retried.
  // retries=0 => single try.
  Result get(const std::string& path, int retries = 0);
  Result post(const std::string& path, const std::string& body,
              const std::string& content_type = "application/json", int retries = 0);

  // Data plane: stream a GET body to `recv` chunk by chunk (not retried — the
  // caller owns replay). Result.body stays empty; bytes counts what was delivered.
  Result get_stream(const std::string& path, Receiver recv, const CallOpts& opts = {});

  // Data plane: download a GET body to a file. Contract:
  //  - Not retried. On any failure the partial file is LEFT at dest_path; resume
  //    continues it, or the caller deletes it.
  //  - opts.resume continues an existing partial via Range. A 206 whose
  //    Content-Range start does not match the offset, or a 416 (the file shrank),
  //    discards the partial and re-fetches the whole file once.
  //  - resume assumes the remote representation is unchanged. Pass opts.if_range
  //    (an ETag saved from an earlier Result.headers) so a changed file makes the
  //    server reply 200 (full) instead of a 206 that would splice corrupt bytes.
  //  - Data-plane timeouts differ from unary: connect 5s, abort if it stalls
  //    (< ~1 KiB/s for 30s), and a 30-min overall cap; CallOpts.timeout_ms
  //    overrides the cap. A large-but-healthy transfer is never cut off by a
  //    fixed total deadline.
  Result download(const std::string& path, const std::string& dest_path,
                  const CallOpts& opts = {});

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// SSE client (libcurl): background connect + parse + auto-reconnect with
// Last-Event-ID. Reconciliation policy (snapshot fetch on reconnect) is the
// business's job.
class EventSource {
 public:
  using EventHandler = std::function<void(const std::string& event, const std::string& data,
                                          const std::string& id)>;
  EventSource(std::string host, int port, std::string path);
  ~EventSource();
  EventSource(const EventSource&) = delete;
  EventSource& operator=(const EventSource&) = delete;

  void on_event(EventHandler fn);
  void set_tls(const std::string& ca_cert_path);  // https + server cert verification
  void start();
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace axle
