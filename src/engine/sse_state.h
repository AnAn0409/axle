// SPDX-License-Identifier: Apache-2.0
// Internal SSE state (private header; not a public API). Shared by sse_stream.cpp
// and the engine write loop in server.cpp.
#pragma once
#include "axle/sse_stream.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

namespace axle::detail {

struct SseState {
  std::mutex m;
  std::condition_variable cv;
  std::deque<SseFrame> q;
  std::size_t cap;
  int heartbeat_ms;
  bool closed = false;
  std::uint64_t generation = 0;
  std::uint64_t next_id = 1;
  std::atomic<std::uint64_t> dropped{0};
  std::function<void()> on_close_fn;

  SseState(std::size_t c, int hb) : cap(c), heartbeat_ms(hb) {}
};

}  // namespace axle::detail
