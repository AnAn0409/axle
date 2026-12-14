// SPDX-License-Identifier: Apache-2.0
#include "axle/response.h"

namespace axle {

Response& Response::status(int http_code) { status_ = http_code; return *this; }

Response& Response::header(std::string_view k, std::string_view v) {
  headers_.emplace(std::string(k), std::string(v));
  return *this;
}

Response& Response::body(std::string_view data, std::string_view ct) {
  body_.assign(data.data(), data.size());
  content_type_ = std::string(ct);
  return *this;
}

Response& Response::text(std::string_view s) { return body(s, "text/plain"); }

Response& Response::file(std::string_view path, std::string_view ct) {
  is_file_ = true;
  file_path_.assign(path.data(), path.size());
  content_type_.assign(ct.data(), ct.size());  // empty => engine auto-detects
  return *this;
}

Response& Response::json(const nlohmann::json& j) {
  return body(j.dump(), "application/json");
}

Response& Response::error(const Status& st) {
  int hs = http_status(st.code);
  if (hs == 0) { status_ = 0; return *this; }  // kCanceled: no response
  status_ = hs;
  nlohmann::json e = {{"code", static_cast<int>(st.code)},
                      {"message", "error"},
                      {"request_id", request_id_}};
  return body(e.dump(), "application/json");
}

Response& Response::set_request_id(std::string_view rid) {
  request_id_ = std::string(rid);
  return *this;
}

}  // namespace axle
