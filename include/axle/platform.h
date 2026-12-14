// SPDX-License-Identifier: Apache-2.0
// Axle platform seam. Core knows no platform; adapters implement
// this neutral interface. One supervisor per process. Health reporting is
// alive-level; richer supervision (deadline/logical) needs business checkpoints.
#pragma once
#include <chrono>
#include <cstdint>

namespace axle {

struct HealthSnapshot {
  bool healthy = true;            // false => stop feeding watchdog
  std::uint64_t stalled_groups = 0;
  std::uint64_t in_flight = 0;
};

struct PlatformCapabilities {
  bool watchdog = false;          // platform service-level watchdog present
  bool suspend_resume = false;    // platform delivers suspend/resume events
};

class IPlatformAgent {
 public:
  virtual ~IPlatformAgent() = default;
  virtual void notify_ready() = 0;
  virtual void notify_stopping() = 0;
  // 0 = platform watchdog disabled (e.g. null adapter).
  virtual std::chrono::milliseconds watchdog_interval() const = 0;
  // Called by Axle's health-supervision thread; NOT an unconditional feed.
  virtual void report_health(const HealthSnapshot& health) = 0;
  virtual PlatformCapabilities capabilities() const = 0;
};

}  // namespace axle
