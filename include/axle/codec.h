// SPDX-License-Identifier: Apache-2.0
// Axle Codec registry — content-type -> ICodec. Ships with JSON only.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "axle/status.h"

namespace axle {

class ICodec {
 public:
  virtual ~ICodec() = default;
  virtual std::string_view name() const = 0;
  virtual std::string_view content_type() const = 0;
  // Validate/parse a request body. Ok = pass; kInvalidArgument = parse failure.
  virtual Status validate(std::string_view body) const = 0;
};

class CodecRegistry {
 public:
  void add(std::shared_ptr<ICodec> codec);
  void set_default(std::string_view name);
  ICodec* find(std::string_view content_type) const;  // nullptr = unregistered (415)
  ICodec* default_codec() const;
  const std::vector<std::shared_ptr<ICodec>>& all() const { return codecs_; }

 private:
  std::vector<std::shared_ptr<ICodec>> codecs_;
  std::map<std::string, ICodec*, std::less<>> by_type_;
  std::string default_name_;
};

// Built-in JSON codec (nlohmann). max_depth / duplicate-key params accepted but not enforced yet.
std::shared_ptr<ICodec> make_json_codec(int max_depth = 64, bool allow_duplicate_keys = false);

}  // namespace axle
