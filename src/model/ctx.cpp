// SPDX-License-Identifier: Apache-2.0
#include "axle/ctx.h"
#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

namespace axle {

struct Ctx::State {
  std::string rid;
  std::atomic<bool> cancelled{false};
  std::atomic<bool> ended{false};  // generation terminated
  std::mutex m;
  bool has_deadline = false;
  std::chrono::steady_clock::time_point deadline{};
  std::vector<std::weak_ptr<State>> children;  // observer table (parent -> child)
};

namespace {
std::string gen_rid() {
  static std::atomic<std::uint64_t> seq{0};
  auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::to_string(ns) + "-" + std::to_string(seq.fetch_add(1));
}
// Cascade cancel to children. Collect under lock, release before recursing
// (no lock held while touching another state -> no deadlock).
void cascade(const std::shared_ptr<Ctx::State>& s) {
  std::vector<std::shared_ptr<Ctx::State>> kids;
  {
    std::lock_guard<std::mutex> lk(s->m);
    for (auto& w : s->children)
      if (auto sp = w.lock()) kids.push_back(sp);
  }
  for (auto& k : kids) {
    k->cancelled.store(true, std::memory_order_release);
    cascade(k);
  }
}
}  // namespace

Ctx::Ctx() : state_(std::make_shared<State>()) { state_->rid = gen_rid(); }
Ctx::Ctx(std::string rid) : state_(std::make_shared<State>()) { state_->rid = std::move(rid); }
Ctx::Ctx(std::shared_ptr<State> s) : state_(std::move(s)) {}

const std::string& Ctx::rid() const { return state_->rid; }

bool Ctx::cancelled() const {
  if (state_->ended.load(std::memory_order_acquire) ||
      state_->cancelled.load(std::memory_order_acquire))
    return true;
  std::lock_guard<std::mutex> lk(state_->m);
  return state_->has_deadline && std::chrono::steady_clock::now() >= state_->deadline;
}

void Ctx::cancel() {
  state_->cancelled.store(true, std::memory_order_release);
  cascade(state_);
}

bool Ctx::has_deadline() const {
  std::lock_guard<std::mutex> lk(state_->m);
  return state_->has_deadline;
}

std::chrono::steady_clock::time_point Ctx::deadline() const {
  std::lock_guard<std::mutex> lk(state_->m);
  return state_->deadline;
}

std::int64_t Ctx::remaining_ms() const {
  std::lock_guard<std::mutex> lk(state_->m);
  if (!state_->has_deadline) return INT64_MAX;
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             state_->deadline - std::chrono::steady_clock::now())
     .count();
}

Ctx Ctx::child_with_timeout(std::int64_t ms) const {
  auto child = std::make_shared<State>();
  child->rid = state_->rid;
  auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  {
    std::lock_guard<std::mutex> lk(state_->m);
    child->has_deadline = true;
    child->deadline = state_->has_deadline ? std::min(state_->deadline, dl) : dl;
    state_->children.push_back(child);  // weak observer
    // Lost-wakeup guard: re-check parent state under the lock after registering.
    if (state_->cancelled.load(std::memory_order_acquire) ||
        state_->ended.load(std::memory_order_acquire))
      child->cancelled.store(true, std::memory_order_release);
  }
  return Ctx(child);
}

void Ctx::end() {
  state_->ended.store(true, std::memory_order_release);
  cascade(state_);
}

}  // namespace axle
