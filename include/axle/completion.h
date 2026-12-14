// SPDX-License-Identifier: Apache-2.0
// Axle Completion — ASYNC done handle. First-wins, generation-safe,
// late Finish discarded. Worker rendezvous primitive.
#pragma once
#include <cstdint>
#include <memory>
#include "axle/status.h"

namespace axle {

class Completion {
 public:
  Completion();
  void Finish(Status st);     // first call wins; later calls are no-ops
  bool finished() const;
  Status status() const;      // meaningful once finished()
  bool wait_for(std::int64_t ms);  // true if finished within ms

  struct State;

 private:
  std::shared_ptr<State> s_;
};

}  // namespace axle
