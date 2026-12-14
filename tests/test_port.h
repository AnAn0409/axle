// SPDX-License-Identifier: Apache-2.0
// Per-test port base so `ctest -j` runs don't collide. Each test target gets a
// unique AXLE_TEST_PORT_BASE via CMake compile definition; offset separates multiple
// servers within one test. Env override allows ad-hoc isolation.
#pragma once
#include <cstdlib>

#ifndef AXLE_TEST_PORT_BASE
#define AXLE_TEST_PORT_BASE 18080
#endif

inline int test_port(int offset = 0) {
  const char* e = std::getenv("AXLE_TEST_PORT_BASE");
  return (e ? std::atoi(e) : AXLE_TEST_PORT_BASE) + offset;
}
