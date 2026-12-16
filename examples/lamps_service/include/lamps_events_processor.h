// SPDX-License-Identifier: Apache-2.0
// Processor for /lamps/events (first-gen by axle-gen). USER-OWNED: fill handler bodies.
#pragma once
#include "axle/axle.h"
#include "lamps_store.h"
#include <memory>

class LampsEventsProcessor {
 public:
  explicit LampsEventsProcessor(std::shared_ptr<LampsStore> store) : store_(store) {}
  void get(const axle::Request& req, axle::SseStream s, axle::Executor exec);
 private:
  std::shared_ptr<LampsStore> store_;
};

