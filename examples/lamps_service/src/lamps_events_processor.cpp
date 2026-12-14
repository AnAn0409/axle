// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/events (USER-OWNED), SSE: push lamp state changes from an executor.
#include "lamps_events_processor.h"
#include <chrono>
#include <thread>

void LampsEventsProcessor::get(const axle::Request&, axle::SseStream s, axle::Executor exec) {
  exec.post([s]() mutable {
    int ts = 0;
    for (int id : {1, 2, 3}) {
      if (!s.alive()) return;             // client gone -> stop cooperatively
      LampEvent ev;
      ev.id = id;
      ev.on = true;
      ev.ts_ms = ts += 50;
      s.send(axle::EventClass::StateChanged, "lamp", nlohmann::json(ev).dump());
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    s.close();
  });
}
