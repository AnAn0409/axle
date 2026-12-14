// SPDX-License-Identifier: Apache-2.0
// Processor for /lamps/selfTest (first-gen by axle-gen). USER-OWNED: fill handler bodies.
#pragma once
#include "axle/axle.h"
#include "lamps_context.h"
#include <memory>

class LampsSelftestProcessor {
 public:
  explicit LampsSelftestProcessor(std::shared_ptr<LampsContext> ctx) : ctx_(ctx) {}
  axle::Status post(const axle::Request& req, std::shared_ptr<axle::Response> res, axle::Completion& done, axle::Executor exec);
 private:
  std::shared_ptr<LampsContext> ctx_;
};

