// SPDX-License-Identifier: Apache-2.0
// Processor for /lamps/selfTest (first-gen by axle-gen). USER-OWNED: fill handler bodies.
#pragma once
#include "axle/axle.h"
#include "lamps_store.h"
#include <memory>

class LampsSelftestProcessor {
 public:
  explicit LampsSelftestProcessor(std::shared_ptr<LampsStore> store) : store_(store) {}
  axle::Status post(const axle::Request& req, std::shared_ptr<axle::Response> res, axle::Completion& done, axle::Executor exec);
 private:
  std::shared_ptr<LampsStore> store_;
};

