// SPDX-License-Identifier: Apache-2.0
// Axle Status — gRPC-derived code set + HTTP additions.
#pragma once
#include <string>
#include <utility>

namespace axle {

enum class Code {
  kOk = 0,
  kCanceled,
  kInvalidArgument,
  kNotFound,
  kAlreadyExists,
  kUnauthenticated,
  kPermissionDenied,
  kResourceExhausted,
  kFailedPrecondition,
  kDeadlineExceeded,
  kAborted,
  kNotImplemented,
  kUnavailable,
  kUnrecoverable,
  kInternal,
  kPayloadTooLarge,
  kUnsupportedMediaType,
  kNotAcceptable,
};

struct Status {
  Code code = Code::kOk;
  int business_code = 0;
  std::string message;  // logged only; never leaked to the wire by default

  Status() = default;
  Status(Code c, std::string msg = {}) : code(c), message(std::move(msg)) {}
  bool ok() const { return code == Code::kOk; }
};

// Uniform Code -> HTTP status mapping. kCanceled has no wire
// response (connection closed); returns 0 to signal "do not write a response".
int http_status(Code c);

}  // namespace axle
