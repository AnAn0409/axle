// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/{id} (USER-OWNED): single lamp state query.
#include "lamps_id_processor.h"
#include <cstdlib>
#include <string>

void LampsIdProcessor::get(const axle::Request& req, axle::Response& res) {
  int id = std::atoi(std::string(req.param("id")).c_str());
  std::lock_guard<std::mutex> lk(store_->mu);
  auto it = store_->lamps.find(id);
  if (it == store_->lamps.end()) {
    res.error(axle::Status(axle::Code::kNotFound, "lamp not found"));
    return;
  }
  LampState out;
  out.id = id;
  out.on = it->second.on;
  out.brightness = it->second.brightness;
  res.json(out);
}
