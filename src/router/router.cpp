// SPDX-License-Identifier: Apache-2.0
#include "axle/router.h"
#include <vector>

namespace axle {

namespace {
std::vector<std::string_view> split(std::string_view s, char d) {
  std::vector<std::string_view> out;
  size_t start = 0;
  while (true) {
    auto pos = s.find(d, start);
    if (pos == std::string_view::npos) { out.push_back(s.substr(start)); break; }
    out.push_back(s.substr(start, pos - start));
    start = pos + 1;
  }
  return out;
}

bool match_pattern(std::string_view pattern, std::string_view path,
                   std::map<std::string, std::string>& params) {
  auto ps = split(pattern, '/');
  auto xs = split(path, '/');
  if (ps.size() != xs.size()) return false;
  for (size_t i = 0; i < ps.size(); ++i) {
    if (ps[i].size() >= 2 && ps[i].front() == '{' && ps[i].back() == '}') {
      params[std::string(ps[i].substr(1, ps[i].size() - 2))] = std::string(xs[i]);
    } else if (ps[i] != xs[i]) {
      return false;
    }
  }
  return true;
}
}  // namespace

void Router::add(std::string_view method, std::string_view pattern, Handler h, Mode m) {
  routes_.push_back(
      Route{std::string(method), std::string(pattern), std::move(h), {}, {}, 0, m});
}

void Router::add_stream(std::string_view pattern, StreamHandler h) {
  routes_.push_back(
      Route{"GET", std::string(pattern), nullptr, std::move(h), {}, 0, Mode::kStream});
}

void Router::add_async(std::string_view method, std::string_view pattern, AsyncHandler h,
                       int deadline_ms) {
  routes_.push_back(Route{std::string(method), std::string(pattern), nullptr, {},
                        std::move(h), deadline_ms, Mode::kAsync});
}

int Router::override_timeout(std::string_view method, std::string_view pattern, int timeout_ms) {
  for (auto& rt : routes_) {
    if (rt.method == method && rt.pattern == pattern) {
      if (rt.mode != Mode::kAsync) return 0;       // sync: deadline not enforced
      if (timeout_ms > rt.deadline_ms) return 1;   // widening -> reject
      rt.deadline_ms = timeout_ms;
      return 0;
    }
  }
  return -1;
}

MatchResult Router::match(std::string_view method, std::string_view path) const {
  MatchResult r;
  std::string allow;
  for (const auto& rt : routes_) {
    std::map<std::string, std::string> p;
    if (match_pattern(rt.pattern, path, p)) {
      r.path_hit = true;
      if (!allow.empty()) allow += ",";
      allow += rt.method;
      if (rt.method == method) { r.route = &rt; r.params = std::move(p); }
    }
  }
  r.allow = allow;
  return r;
}

}  // namespace axle
