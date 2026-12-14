// SPDX-License-Identifier: Apache-2.0
#include "axle/codec.h"
#include <nlohmann/json.hpp>

namespace axle {

void CodecRegistry::add(std::shared_ptr<ICodec> codec) {
  by_type_[std::string(codec->content_type())] = codec.get();
  codecs_.push_back(std::move(codec));
}

void CodecRegistry::set_default(std::string_view name) { default_name_ = std::string(name); }

ICodec* CodecRegistry::find(std::string_view content_type) const {
  auto it = by_type_.find(std::string(content_type));
  return it == by_type_.end() ? nullptr : it->second;
}

ICodec* CodecRegistry::default_codec() const {
  for (const auto& c : codecs_)
    if (c->name() == default_name_) return c.get();
  return nullptr;
}

namespace {
class JsonCodec : public ICodec {
 public:
  JsonCodec(int max_depth, bool allow_dup) {
    (void)max_depth; (void)allow_dup;  // depth/duplicate-key guards: not yet enforced
  }
  std::string_view name() const override { return "json"; }
  std::string_view content_type() const override { return "application/json"; }
  Status validate(std::string_view body) const override {
    if (body.empty()) return Status();
    auto j = nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return Status(Code::kInvalidArgument, "invalid JSON");
    return Status();
  }
};
}  // namespace

std::shared_ptr<ICodec> make_json_codec(int max_depth, bool allow_duplicate_keys) {
  return std::make_shared<JsonCodec>(max_depth, allow_duplicate_keys);
}

}  // namespace axle
