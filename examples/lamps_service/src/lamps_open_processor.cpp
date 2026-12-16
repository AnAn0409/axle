// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/open (USER-OWNED): turn on the given lamps.
#include "lamps_open_processor.h"

void LampsOpenProcessor::post(const axle::Request& req, axle::Response& res) {
  auto in = req.json_as<LampIds>();
  LampList out;
  std::lock_guard<std::mutex> lk(store_->mu);
  for (int id : in.ids) {
    auto it = store_->lamps.find(id);
    if (it == store_->lamps.end()) continue;
    it->second.on = true;
    LampState s;
    s.id = id;
    s.on = true;
    s.brightness = it->second.brightness;
    out.items.push_back(s);
  }
  res.json(out);
}
