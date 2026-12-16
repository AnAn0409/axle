// SPDX-License-Identifier: Apache-2.0
// Processor for /lamps/brightness (first-gen by axle-gen). USER-OWNED: fill handler bodies.
#pragma once
#include "axle/axle.h"
#include "lamps_store.h"
#include <memory>

class LampsBrightnessProcessor {
 public:
  explicit LampsBrightnessProcessor(std::shared_ptr<LampsStore> store) : store_(store) {}
  void post(const axle::Request& req, axle::Response& res);
 private:
  std::shared_ptr<LampsStore> store_;
};

