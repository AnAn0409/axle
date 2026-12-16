// SPDX-License-Identifier: Apache-2.0
// Plugin-mode entry (user-owned). The fixed axle_host dlopens this .so and calls axle_register.
// The generated route table wires one processor per command and calls your lamps_extend hook.
#include <axle/plugin.h>
#include "lamps_routes.gen.h"

AXLE_PLUGIN {
  register_lamps_routes_gen(srv, config);
}
