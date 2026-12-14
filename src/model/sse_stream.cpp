// SPDX-License-Identifier: Apache-2.0
#include "axle/sse_stream.h"
#include "engine/sse_state.h"
#include <utility>

namespace axle {

namespace {
std::atomic<std::uint64_t> g_sse_dropped{0};
}

std::uint64_t sse_dropped_total() { return g_sse_dropped.load(); }

SseStream::SseStream(std::shared_ptr<detail::SseState> s) : s_(std::move(s)) {}

SseStream SseStream::make(std::size_t queue_cap, int heartbeat_ms) {
  return SseStream(std::make_shared<detail::SseState>(queue_cap, heartbeat_ms));
}

SendResult SseStream::send(EventClass cls, std::string_view event, std::string_view data,
                           std::string_view id) {
  if (!s_) return SendResult::BadState;
  auto& st = *s_;
  std::unique_lock<std::mutex> lk(st.m);
  if (st.closed) return SendResult::Canceled;

  SseFrame f;
  f.cls = cls;
  f.event = std::string(event);
  f.data = std::string(data);
  f.id = id.empty() ? std::to_string(st.next_id++) : std::string(id);

  if (cls == EventClass::Snapshot) {
    if (st.q.size() >= st.cap) {
      st.dropped.fetch_add(1);
      g_sse_dropped.fetch_add(1);
      return SendResult::Ok;
    }
    st.q.push_back(std::move(f));
    st.cv.notify_one();
    return SendResult::Ok;
  }
  if (cls == EventClass::Progress) {
    if (st.q.size() >= st.cap) {
      st.q.pop_front();
      st.dropped.fetch_add(1);
      g_sse_dropped.fetch_add(1);
    }  // coalesce
    st.q.push_back(std::move(f));
    st.cv.notify_one();
    return SendResult::Ok;
  }

  // StateChanged / Result: need room; drop oldest Progress to make room.
  if (st.q.size() >= st.cap) {
    bool made = false;
    for (auto it = st.q.begin(); it != st.q.end(); ++it) {
      if (it->cls == EventClass::Progress) {
        st.q.erase(it);
        st.dropped.fetch_add(1);
        g_sse_dropped.fetch_add(1);
        made = true;
        break;
      }
    }
    if (!made) {
      if (cls == EventClass::Result) {
        st.closed = true;  // never silently lost -> explicit close
        st.generation++;
        st.cv.notify_all();
        return SendResult::Canceled;
      }
      return SendResult::Full;  // StateChanged could not get room
    }
  }
  st.q.push_back(std::move(f));
  st.cv.notify_one();
  return SendResult::Ok;
}

void SseStream::close() {
  if (!s_) return;
  auto& st = *s_;
  std::function<void()> fn;
  {
    std::unique_lock<std::mutex> lk(st.m);
    if (st.closed) return;
    st.closed = true;
    st.generation++;
    fn = st.on_close_fn;
    st.cv.notify_all();
  }
  if (fn) fn();  // called without lock held (no business callback under lock)
}

bool SseStream::alive() const {
  if (!s_) return false;
  std::unique_lock<std::mutex> lk(s_->m);
  return !s_->closed;
}

void SseStream::on_close(std::function<void()> fn) {
  if (!s_) return;
  std::unique_lock<std::mutex> lk(s_->m);
  s_->on_close_fn = std::move(fn);
}

}  // namespace axle
