// SPDX-License-Identifier: Apache-2.0
// Shared context for lamps (first-gen by axle-gen). USER-OWNED: fill shared state.
// Injected into every processor. THREAD SAFETY: sync handlers run concurrently ->
// guard mutable state with the mutex.
#pragma once
#include "lamps_dto.gen.h"
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

struct Lamp {
  bool on = false;
  int brightness = 50;  // 0..100
};

struct LampsContext {
  std::mutex mu;                 // guards lamps
  std::map<int, Lamp> lamps;     // id -> state
  // Data plane: directory of log artifacts offered for (resumable) download.
  // The control plane above stays small-concurrency JSON; bulk transfer is
  // served from here via Response::file() -> Range/206.
  std::filesystem::path log_dir;
  LampsContext() {
    for (int id : {1, 2, 3}) lamps[id] = Lamp{};
    // Seed a sample log so the download endpoint has a real artifact to serve.
    log_dir = std::filesystem::temp_directory_path() / "axle_lamps_logs";
    std::error_code ec;
    std::filesystem::create_directories(log_dir, ec);
    std::ofstream(log_dir / "lamp-1.log", std::ios::binary)
        << "lamp 1 self-test: PASSED\nbrightness 50\nfirmware 0.1.0\n";
  }
};
