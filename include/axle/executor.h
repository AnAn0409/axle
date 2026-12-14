// SPDX-License-Identifier: Apache-2.0
// Axle Executor — public background-execution entry. Business code
// must use this instead of raw std::thread. Named bounded group within quota.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace axle {

class Executor {
 public:
  Executor() = default;
  bool post(std::function<void()> fn) const;  // false if queue full or stopped
  void stop();              // signal stop; cooperative tasks should poll stopped()
  bool stopped() const;
  std::string name() const;
  std::size_t pending() const;          // queued (not yet running) tasks
  std::size_t thread_count() const;
  // Stalled iff has queued/running work AND no completion for threshold_ms.
  // An idle group (no work) is normal, never stalled.
  bool stalled(std::int64_t threshold_ms) const;

  static Executor make(std::string name, std::size_t threads, std::size_t queue);

  struct Group;

 private:
  explicit Executor(std::shared_ptr<Group> g);
  std::shared_ptr<Group> g_;
};

}  // namespace axle
