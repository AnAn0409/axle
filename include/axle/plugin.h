// SPDX-License-Identifier: Apache-2.0
// Axle plugin interface (plugin mode). A business plugin is a
// shared library (.so/.dll) that exports ONE C entry point:
//
//     extern "C" void axle_register(axle::Server& srv, const nlohmann::json& config);
//
// Route registration happens inside it (generated table + extend hook, or hand-written).
// The generic host (axle_host) dlopens the plugin and calls axle_register with its
// Server plus the plugin's opaque config (axle.json plugins[].config), which the
// framework passes through without interpreting. Plugins link the SAME shared
// libaxle and toolchain as the host (C++ ABI); the host never dlcloses (handler
// code stays resident).
#pragma once
#include "axle/axle.h"
#include <nlohmann/json.hpp>

namespace axle {
using PluginRegisterFn = void (*)(Server&, const nlohmann::json&);
}

// Convenience for business plugins:
//   AXLE_PLUGIN { srv.get(...);... }
// expands to the exported axle_register body (srv + config in scope).
#define AXLE_PLUGIN extern "C" void axle_register(axle::Server& srv, const nlohmann::json& config)
