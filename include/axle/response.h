// SPDX-License-Identifier: Apache-2.0
// Axle Response — transport-neutral response builder. No httplib types.
#pragma once
#include <map>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>
#include "axle/status.h"

namespace axle {

class Response {
 public:
  Response& status(int http_code);
  Response& header(std::string_view k, std::string_view v);
  Response& body(std::string_view data, std::string_view content_type);
  Response& text(std::string_view s);
  Response& json(const nlohmann::json& j);
  Response& error(const Status& st);  // maps Code->HTTP + default error body
  Response& set_request_id(std::string_view rid);  // injected into error body

  // Data-plane download: stream a file from disk as the body. The engine
  // memory-maps it and serves it in chunks, so memory stays flat regardless of
  // file size. Range/206 (resumable download), Content-Range, 404 (missing
  // file) and 416 (unsatisfiable range) are decided by the HTTP engine, not
  // here — an empty content_type lets it auto-detect MIME from the extension.
  Response& file(std::string_view path, std::string_view content_type = {});

  int status_code() const { return status_; }
  const std::multimap<std::string, std::string>& headers() const { return headers_; }
  const std::string& body_str() const { return body_; }
  const std::string& content_type() const { return content_type_; }
  bool is_file() const { return is_file_; }
  const std::string& file_path() const { return file_path_; }

 private:
  int status_ = 200;
  std::multimap<std::string, std::string> headers_;
  std::string body_;
  std::string content_type_ = "text/plain";
  std::string request_id_;
  bool is_file_ = false;
  std::string file_path_;
};

}  // namespace axle
