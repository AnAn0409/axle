// SPDX-License-Identifier: Apache-2.0
// Axle Filter / middleware chain. Pre-handler gates; non-Ok
// short-circuits to an error response (unless the middleware set a custom status,
// e.g. 429). Built-in gates (CIDR -> rate-limit) run before user middleware.
#pragma once
#include <functional>
#include <string>
#include <vector>
#include "axle/status.h"

namespace axle {

class Request;
class Response;

// Pre-handler middleware. Return kOk to continue; non-Ok short-circuits.
using Middleware = std::function<Status(const Request&, Response&)>;

// Allow only peer IPs within the given IPv4 CIDRs. Empty list => allow all.
// Non-matching peer -> kPermissionDenied (403).
Middleware make_cidr_filter(std::vector<std::string> allow_cidr);

// Global token-bucket rate limit (max_per_sec). Over limit -> 429.
Middleware make_rate_limit_filter(int max_per_sec);

}  // namespace axle
