// SPDX-License-Identifier: Apache-2.0
// Business config for lamps (USER-OWNED). Parsed from the plugin's config object
// in axle.json (plugins[].config), which the host passes to the store constructor.
// The framework treats this as opaque json; the shape is the business's own.
// WITH_DEFAULT tolerates missing keys, so an empty config still loads (defaults).
#pragma once
#include <nlohmann/json.hpp>
#include <string>

struct LampsCfg {
  std::string log_path;           // dir for downloadable log artifacts ("" = temp default)
  std::string charset = "utf-8";  // charset advertised on served text
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LampsCfg, log_path, charset)
