// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/query (USER-OWNED): batch query by ids.
#include "lamps_query_processor.h"

void LampsQueryProcessor::post(const axle::Request& req, axle::Response& res) {
  auto in = req.json_as<LampIds>();
  LampList out;
  std::lock_guard<std::mutex> lk(store_->mu);
  for (int id : in.ids) {
    auto it = store_->lamps.find(id);
    if (it == store_->lamps.end()) continue;
    LampState s;
    s.id = id;
    s.on = it->second.on;
    s.brightness = it->second.brightness;
    out.items.push_back(s);
  }
  res.json(out);
}
