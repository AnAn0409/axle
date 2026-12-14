// SPDX-License-Identifier: Apache-2.0
// Axle plugin interface (plugin mode). A business plugin is a
// shared library (.so/.dll) that exports ONE C entry point:
//
//     extern "C" void axle_register(axle::Server& srv);
//
// Route registration happens inside it (generated table + extend hook, or hand-written).
// The generic host (axle_host) dlopens the plugin and calls axle_register with its
// Server. Plugins link the SAME shared libaxle and toolchain as the host (C++ ABI);
// the host never dlcloses (handler code stays resident).
#pragma once
#include "axle/axle.h"

namespace axle {
using PluginRegisterFn = void (*)(Server&);
}

// Convenience for business plugins:
//   AXLE_PLUGIN { srv.get(...);... }
// expands to the exported axle_register function body.
#define AXLE_PLUGIN extern "C" void axle_register(axle::Server& srv)
