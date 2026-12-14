// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/brightness (USER-OWNED): apply a delta to the given lamps.
#include "lamps_brightness_processor.h"
#include <algorithm>

void LampsBrightnessProcessor::post(const axle::Request& req, axle::Response& res) {
  auto in = req.json_as<BrightnessReq>();
  BrightnessRsp out;
  std::lock_guard<std::mutex> lk(ctx_->mu);
  for (int id : in.ids) {
    LampReading r;
    r.id = id;
    auto it = ctx_->lamps.find(id);
    if (it != ctx_->lamps.end()) {
      it->second.brightness = std::clamp(static_cast<int>(it->second.brightness + in.delta), 0, 100);
      r.lum = it->second.brightness;
      r.ok = true;
    } else {
      r.lum = 0;
      r.ok = false;
    }
    out.items.push_back(r);
  }
  res.json(out);
}
