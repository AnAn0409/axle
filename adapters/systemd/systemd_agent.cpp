// SPDX-License-Identifier: Apache-2.0
#include "systemd_agent.h"
#include <cstdlib>
#include <cstring>

#ifdef __linux__
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace axle {

SystemdAgent::SystemdAgent() {
  if (const char* s = std::getenv("NOTIFY_SOCKET")) socket_path_ = s;
  if (const char* w = std::getenv("WATCHDOG_USEC")) {
    // WATCHDOG_USEC is microseconds; systemd expects feed at half the interval.
    long long us = std::atoll(w);
    if (us > 0) wd_ = std::chrono::milliseconds(us / 1000 / 2);
  }
}

void SystemdAgent::send(const char* state) {
#ifdef __linux__
  if (socket_path_.empty()) return;
  int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (fd < 0) return;
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::strncpy(addr.sun_path, socket_path_.c_str(), sizeof(addr.sun_path) - 1);
  if (addr.sun_path[0] == '@') addr.sun_path[0] = '\0';  // abstract namespace
  sendto(fd, state, std::strlen(state), 0, (sockaddr*)&addr, sizeof(addr));
  close(fd);
#else
  (void)state;
#endif
}

void SystemdAgent::notify_ready() { send("READY=1"); }
void SystemdAgent::notify_stopping() { send("STOPPING=1"); }

std::chrono::milliseconds SystemdAgent::watchdog_interval() const { return wd_; }

void SystemdAgent::report_health(const HealthSnapshot& health) {
  if (health.healthy) send("WATCHDOG=1");  // unhealthy => skip feed => systemd restarts
}

PlatformCapabilities SystemdAgent::capabilities() const {
  PlatformCapabilities c;
  c.watchdog = wd_.count() > 0;
  c.suspend_resume = false;  // systemd v1: no per-service suspend (logind later)
  return c;
}

}  // namespace axle
