// SPDX-License-Identifier: Apache-2.0
#include "axle/status.h"

namespace axle {

int http_status(Code c) {
  switch (c) {
    case Code::kOk: return 200;
    case Code::kInvalidArgument: return 400;
    case Code::kUnauthenticated: return 401;
    case Code::kPermissionDenied: return 403;
    case Code::kNotFound: return 404;
    case Code::kAlreadyExists: return 409;
    case Code::kFailedPrecondition: return 409;
    case Code::kResourceExhausted: return 503;  // queue; rate-limit maps to 429 separately
    case Code::kDeadlineExceeded: return 504;
    case Code::kNotImplemented: return 501;
    case Code::kUnavailable: return 503;
    case Code::kInternal: return 500;
    case Code::kUnrecoverable: return 500;
    case Code::kPayloadTooLarge: return 413;
    case Code::kUnsupportedMediaType: return 415;
    case Code::kNotAcceptable: return 406;
    case Code::kAborted: return 409;
    case Code::kCanceled: return 0;  // no wire response; connection closed (499 internal only)
  }
  return 500;
}

}  // namespace axle
