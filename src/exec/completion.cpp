// SPDX-License-Identifier: Apache-2.0
#include "axle/completion.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace axle {

struct Completion::State {
  std::mutex m;
  std::condition_variable cv;
  bool done = false;
  std::uint64_t generation = 0;  // increments on first Finish; late Finish ignored
  Status st;
};

Completion::Completion() : s_(std::make_shared<State>()) {}

void Completion::Finish(Status st) {
  std::unique_lock<std::mutex> lk(s_->m);
  if (s_->done) return;  // first-wins; late/duplicate discarded
  s_->done = true;
  ++s_->generation;
  s_->st = std::move(st);
  s_->cv.notify_all();
}

bool Completion::finished() const {
  std::unique_lock<std::mutex> lk(s_->m);
  return s_->done;
}

Status Completion::status() const {
  std::unique_lock<std::mutex> lk(s_->m);
  return s_->st;
}

bool Completion::wait_for(std::int64_t ms) {
  std::unique_lock<std::mutex> lk(s_->m);
  return s_->cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return s_->done; });
}

}  // namespace axle
