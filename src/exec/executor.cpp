// SPDX-License-Identifier: Apache-2.0
#include "axle/executor.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace axle {

namespace {
std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
     .count();
}
}  // namespace

struct Executor::Group {
  std::string name;
  std::size_t cap;
  std::vector<std::thread> threads;
  std::deque<std::function<void()>> jobs;
  std::mutex m;
  std::condition_variable cv;
  bool stop = false;
  std::atomic<int> running{0};
  std::atomic<std::int64_t> last_completion{now_ms()};

  Group(std::string n, std::size_t t, std::size_t q) : name(std::move(n)), cap(q) {
    for (std::size_t i = 0; i < t; ++i) threads.emplace_back([this] { run(); });
  }
  ~Group() {
    shutdown();
    for (auto& t : threads) if (t.joinable()) t.join();
  }
  void shutdown() {
    { std::lock_guard<std::mutex> lk(m); stop = true; }
    cv.notify_all();
  }
  bool is_stopped() {
    std::lock_guard<std::mutex> lk(m);
    return stop;
  }
  void run() {
    for (;;) {
      std::function<void()> fn;
      {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&] { return !jobs.empty() || stop; });
        if (stop && jobs.empty()) return;
        fn = std::move(jobs.front());
        jobs.pop_front();
      }
      running.fetch_add(1);
      try {
        fn();
      } catch (const std::exception& e) {
        std::fprintf(stderr, "[executor] task exception: %s\n", e.what());
      } catch (...) {
        std::fprintf(stderr, "[executor] task exception (unknown)\n");
      }
      running.fetch_sub(1);
      last_completion.store(now_ms());
    }
  }
  bool stalled(std::int64_t threshold_ms) {
    bool has_work = pending() > 0 || running.load() > 0;
    if (!has_work) return false;  // idle group is normal, not stalled
    return now_ms() - last_completion.load() > threshold_ms;
  }
  bool post(std::function<void()> fn) {
    std::unique_lock<std::mutex> lk(m);
    if (stop || jobs.size() >= cap) return false;
    jobs.push_back(std::move(fn));
    cv.notify_one();
    return true;
  }
  std::size_t pending() {
    std::unique_lock<std::mutex> lk(m);
    return jobs.size();
  }
};

Executor::Executor(std::shared_ptr<Group> g) : g_(std::move(g)) {}

Executor Executor::make(std::string name, std::size_t threads, std::size_t queue) {
  return Executor(std::make_shared<Group>(std::move(name), threads, queue));
}

bool Executor::post(std::function<void()> fn) const {
  return g_ ? g_->post(std::move(fn)) : false;
}
void Executor::stop() { if (g_) g_->shutdown(); }
bool Executor::stopped() const { return g_ ? g_->is_stopped() : true; }
std::string Executor::name() const { return g_ ? g_->name : std::string(); }
std::size_t Executor::pending() const { return g_ ? g_->pending() : 0; }
std::size_t Executor::thread_count() const { return g_ ? g_->threads.size() : 0; }
bool Executor::stalled(std::int64_t threshold_ms) const {
  return g_ ? g_->stalled(threshold_ms) : false;
}

}  // namespace axle
