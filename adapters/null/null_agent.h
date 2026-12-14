// SPDX-License-Identifier: Apache-2.0
// Null platform agent — tests / unsupervised runs. No watchdog, no events.
#pragma once
#include "axle/platform.h"

namespace axle {

class NullAgent : public IPlatformAgent {
 public:
  void notify_ready() override {}
  void notify_stopping() override {}
  std::chrono::milliseconds watchdog_interval() const override {
    return std::chrono::milliseconds(0);
  }
  void report_health(const HealthSnapshot&) override {}
  PlatformCapabilities capabilities() const override { return {}; }
};

}  // namespace axle
