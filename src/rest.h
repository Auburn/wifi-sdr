// SPDX-License-Identifier: GPL-2.0-only
// WSDR_REST_US: how long (us, at most 1000; unset: not at all) a receiver sleeps once it has taken all samples, so that they
// come in batches: fewer wake-ups on a small board. The time of a gapped USB bank gets later by up to as much.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>
namespace wsdr {
inline long rest_us() {
  static const long us = [] {
    const char *e = std::getenv("WSDR_REST_US");
    return std::clamp(e ? std::atol(e) : 0L, 0L, 1000L);
  }();
  return us;
}
inline void rx_rest() {
  if (rest_us())
    std::this_thread::sleep_for(std::chrono::microseconds(rest_us()));
}
} // namespace wsdr
