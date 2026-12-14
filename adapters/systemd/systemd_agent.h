// SPDX-License-Identifier: Apache-2.0
// systemd platform agent — hand-written sd_notify (NOTIFY_SOCKET datagram),
// no libsystemd link dependency. watchdog_interval from WatchdogSec.
#pragma once
#include "axle/platform.h"
#include <string>

namespace axle {

class SystemdAgent : public IPlatformAgent {
 public:
  SystemdAgent();
  void notify_ready() override;
  void notify_stopping() override;
  std::chrono::milliseconds watchdog_interval() const override;
  void report_health(const HealthSnapshot& health) override;
  PlatformCapabilities capabilities() const override;

 private:
  void send(const char* state);
  std::string socket_path_;          // NOTIFY_SOCKET (empty => not under systemd)
  std::chrono::milliseconds wd_{0};  // WatchdogSec
};

}  // namespace axle
