// SPDX-License-Identifier: Apache-2.0
// Axle SseStream — copyable owned handle. Thread-safe send() from any
// executor thread; valid after handler returns; late send after close -> Canceled.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace axle {

enum class EventClass { Progress, Snapshot, StateChanged, Result };
enum class SendResult { Ok, Full, Canceled, BadState };

struct SseFrame {
  std::string id;
  std::string event;
  std::string data;
  std::uint32_t retry_ms = 0;
  EventClass cls = EventClass::Progress;
};

namespace detail { struct SseState; }

class SseStream {
 public:
  SseStream() = default;

  // Tiered overflow: Progress coalesces; Snapshot droppable;
  // StateChanged/Result survive ahead of progress; Result never silently lost
  // (cannot enqueue -> framework closes the stream -> Canceled).
  SendResult send(EventClass cls, std::string_view event, std::string_view data,
                  std::string_view id = {});
  void close();
  bool alive() const;
  void on_close(std::function<void()> fn);

  static SseStream make(std::size_t queue_cap, int heartbeat_ms);

  // Engine writer access (internal).
  std::shared_ptr<detail::SseState> state() const { return s_; }

 private:
  explicit SseStream(std::shared_ptr<detail::SseState> s);
  std::shared_ptr<detail::SseState> s_;
};

// Global count of dropped/coalesced SSE events across all streams (for /metrics).
std::uint64_t sse_dropped_total();

}  // namespace axle
