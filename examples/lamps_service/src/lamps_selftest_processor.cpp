// SPDX-License-Identifier: Apache-2.0
// Filled business for /lamps/selfTest (USER-OWNED), async: accept -> bounded work -> Completion.
// Engine enforces the 20s deadline (504 on overrun); a late Finish is discarded.
#include "lamps_selftest_processor.h"
#include <chrono>
#include <thread>

axle::Status LampsSelftestProcessor::post(const axle::Request& req,
                                          std::shared_ptr<axle::Response> res,
                                          axle::Completion& done, axle::Executor exec) {
  auto in = req.json_as<LampIds>();
  exec.post([in, res, done]() mutable {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // simulate the test
    SelfTestResult out;
    for (int id : in.ids) {
      if (id % 2 == 0) out.failed.push_back(id);
      else out.passed.push_back(id);
    }
    res->json(out);                       // write Response BEFORE Finish
    done.Finish(axle::Status(axle::Code::kOk));
  });
  return axle::Status(axle::Code::kOk);   // pending: engine waits for Completion / deadline
}
