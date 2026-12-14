// SPDX-License-Identifier: Apache-2.0
#include "axle/request.h"
#include <algorithm>
#include <cctype>

namespace axle {

namespace {
std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}
}  // namespace

std::string_view Request::query(std::string_view key) const {
  // parse raw_query "a=1&b=2"
  std::string_view q = raw_query;
  while (!q.empty()) {
    auto amp = q.find('&');
    auto pair = q.substr(0, amp);
    auto eq = pair.find('=');
    auto k = pair.substr(0, eq);
    if (k == key) return eq == std::string_view::npos ? std::string_view{} : pair.substr(eq + 1);
    if (amp == std::string_view::npos) break;
    q.remove_prefix(amp + 1);
  }
  return {};
}

std::string_view Request::param(std::string_view name) const {
  auto it = params.find(std::string(name));
  return it == params.end() ? std::string_view{} : std::string_view(it->second);
}

std::string_view Request::header(std::string_view key) const {
  auto lk = lower(key);
  for (const auto& kv : headers) {
    if (lower(kv.first) == lk) return kv.second;
  }
  return {};
}

nlohmann::json Request::json() const { return nlohmann::json::parse(body); }

}  // namespace axle
