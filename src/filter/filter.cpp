// SPDX-License-Identifier: Apache-2.0
#include "axle/filter.h"
#include "axle/request.h"
#include "axle/response.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <sstream>

namespace axle {

namespace {
bool parse_ip(const std::string& s, std::uint32_t& out) {
  std::uint32_t a, b, c, d;
  char d1, d2, d3;
  std::istringstream ss(s);
  if (!(ss >> a >> d1 >> b >> d2 >> c >> d3 >> d)) return false;
  if (d1 != '.' || d2 != '.' || d3 != '.') return false;
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  std::string rest;
  if (ss >> rest) return false;  // trailing garbage
  out = (a << 24) | (b << 16) | (c << 8) | d;
  return true;
}
bool ip_in_cidr(const std::string& ip, const std::string& cidr) {
  auto slash = cidr.find('/');
  std::string net = cidr.substr(0, slash);
  int prefix = (slash == std::string::npos) ? 32 : std::atoi(cidr.substr(slash + 1).c_str());
  if (prefix < 0 || prefix > 32) return false;
  std::uint32_t ipn, netn;
  if (!parse_ip(ip, ipn) || !parse_ip(net, netn)) return false;  // invalid -> no match (fail closed)
  if (prefix == 0) return true;
  std::uint32_t mask = 0xFFFFFFFFu << (32 - prefix);
  return (ipn & mask) == (netn & mask);
}
}  // namespace

Middleware make_cidr_filter(std::vector<std::string> allow_cidr) {
  auto allow = std::make_shared<std::vector<std::string>>(std::move(allow_cidr));
  return [allow](const Request& req, Response&) -> Status {
    if (allow->empty()) return Status();
    for (const auto& cidr : *allow)
      if (ip_in_cidr(req.peer_addr, cidr)) return Status();
    return Status(Code::kPermissionDenied, "peer not in allow_cidr");
  };
}

Middleware make_rate_limit_filter(int max_per_sec) {
  struct State {
    std::mutex m;
    double tokens;
    std::chrono::steady_clock::time_point last;
    int rate;
    explicit State(int r) : tokens(r), last(std::chrono::steady_clock::now()), rate(r) {}
  };
  auto st = std::make_shared<State>(max_per_sec);
  return [st](const Request&, Response& res) -> Status {
    if (st->rate <= 0) return Status();
    std::lock_guard<std::mutex> lk(st->m);
    auto now = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(now - st->last).count();
    st->last = now;
    st->tokens += elapsed * st->rate;
    if (st->tokens > st->rate) st->tokens = st->rate;  // cap burst at 1s worth
    if (st->tokens >= 1.0) {
      st->tokens -= 1.0;
      return Status();
    }
    res.status(429).header("Retry-After", "1").body(
        R"({"code":429,"message":"rate limited"})", "application/json");
    return Status(Code::kResourceExhausted, "rate limited");
  };
}

}  // namespace axle
